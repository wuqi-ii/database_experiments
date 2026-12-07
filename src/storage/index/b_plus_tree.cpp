#include <algorithm>
#include <array>
#include <chrono>  // NOLINT
#include <cstring>
#include <memory>
#include <string>
#include <thread>  // NOLINT
#include <unordered_map>

#include "common/exception.h"
#include "common/logger.h"
#include "common/rid.h"
#include "storage/index/b_plus_tree.h"
#include "storage/page/header_page.h"

namespace bustub {

INDEX_TEMPLATE_ARGUMENTS
struct BPLUSTREE_TYPE::OperationContext {
  struct HeldPage {
    Page *page_;
    bool dirty_{false};
    bool fresh_{false};
    std::unique_ptr<std::array<char, BUSTUB_PAGE_SIZE>> before_;
  };

  OperationContext(BPLUSTREE_TYPE *tree, Operation operation, Transaction *transaction)
      : tree_(tree),
        operation_(operation),
        owned_transaction_(transaction == nullptr ? std::make_unique<Transaction>(INVALID_TXN_ID) : nullptr),
        transaction_(transaction == nullptr ? owned_transaction_.get() : transaction),
        root_guard_(tree->root_latch_),
        root_before_(tree->root_page_id_.load()) {}

  ~OperationContext() { ReleaseAll(); }

  auto Fetch(page_id_t id) -> Page * {
    auto found = held_.find(id);
    if (found != held_.end()) {
      return found->second.page_;
    }
    auto *page = tree_->buffer_pool_manager_->FetchPage(id);
    if (page == nullptr) {
      throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to fetch B+ tree page");
    }
    return Adopt(page, false);
  }

  auto Adopt(Page *page, bool fresh) -> Page * {
    if (operation_ == Operation::SEARCH) {
      page->RLatch();
    } else {
      page->WLatch();
    }
    const auto id = page->GetPageId();
    try {
      held_.emplace(id, HeldPage{page, false, fresh, nullptr});
    } catch (...) {
      Unlock(page);
      tree_->buffer_pool_manager_->UnpinPage(id, false);
      if (fresh) {
        tree_->buffer_pool_manager_->DeletePage(id);
      }
      throw;
    }
    transaction_->AddIntoPageSet(page);
    return page;
  }

  auto NewPage() -> Page * {
    page_id_t id = INVALID_PAGE_ID;
    auto *page = tree_->buffer_pool_manager_->NewPage(&id);
    if (page == nullptr) {
      throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to allocate B+ tree page");
    }
    try {
      new_pages_.push_back(id);
    } catch (...) {
      tree_->buffer_pool_manager_->UnpinPage(id, false);
      tree_->buffer_pool_manager_->DeletePage(id);
      throw;
    }
    return Adopt(page, true);
  }

  void Dirty(Page *page) {
    auto &held = held_.at(page->GetPageId());
    if (!held.fresh_ && held.before_ == nullptr) {
      auto image = std::make_unique<std::array<char, BUSTUB_PAGE_SIZE>>();
      std::memcpy(image->data(), page->GetData(), BUSTUB_PAGE_SIZE);
      held.before_ = std::move(image);
    }
    held.dirty_ = true;
  }

  auto Contains(page_id_t id) const -> bool { return held_.count(id) != 0; }

  void KeepOnly(page_id_t id) {
    for (auto it = held_.begin(); it != held_.end();) {
      auto current = it++;
      if (current->first != id) {
        Drop(current->first);
      }
    }
    if (root_guard_.owns_lock()) {
      root_guard_.unlock();
    }
  }

  void Forget(Page *page) {
    auto &pages = *transaction_->GetPageSet();
    auto it = std::find(pages.begin(), pages.end(), page);
    if (it != pages.end()) {
      pages.erase(it);
    }
  }

  void Unlock(Page *page) const {
    if (operation_ == Operation::SEARCH) {
      page->RUnlatch();
    } else {
      page->WUnlatch();
    }
  }

  void Drop(page_id_t id) {
    auto it = held_.find(id);
    if (it == held_.end()) {
      return;
    }
    auto *page = it->second.page_;
    bool dirty = it->second.dirty_;
    Forget(page);
    Unlock(page);
    tree_->buffer_pool_manager_->UnpinPage(id, dirty);
    held_.erase(it);
  }

  // Transfer only the pin. Iterators cache the item without retaining a latch.
  auto ExtractPin(Page *page) -> Page * {
    Forget(page);
    Unlock(page);
    held_.erase(page->GetPageId());
    return page;
  }

  void ReleaseAll() {
    while (!held_.empty()) {
      Drop(held_.begin()->first);
    }
    if (root_guard_.owns_lock()) {
      root_guard_.unlock();
    }
  }

  auto IsRetired(page_id_t id) const -> bool {
    return std::find(retired_.begin(), retired_.end(), id) != retired_.end();
  }

  void Retire(Page *page) {
    const auto id = page->GetPageId();
    if (IsRetired(id)) {
      return;
    }
    retired_.push_back(id);
    if (transaction_->GetDeletedPageSet()->count(id) == 0) {
      own_deleted_.push_back(id);
      transaction_->AddIntoDeletedPageSet(id);
    }
    Dirty(page);
    reinterpret_cast<BPlusTreePage *>(page->GetData())->SetPageId(INVALID_PAGE_ID);
  }

  void Commit() {
    ReleaseAll();
    for (auto id : retired_) {
      tree_->buffer_pool_manager_->DeletePage(id);
    }
    for (auto id : own_deleted_) {
      transaction_->GetDeletedPageSet()->erase(id);
    }
  }

  void Rollback() {
    for (auto &[id, held] : held_) {
      if (held.before_ != nullptr) {
        std::memcpy(held.page_->GetData(), held.before_->data(), BUSTUB_PAGE_SIZE);
        held.dirty_ = true;
      }
    }
    if (root_changed_) {
      tree_->root_page_id_.store(root_before_);
    }
    // Fresh pages are unreachable after the saved old page images are restored.
    // Release them before fetching children whose parent field needs restoring.
    for (auto id : new_pages_) {
      Drop(id);
      tree_->buffer_pool_manager_->DeletePage(id);
    }
    for (auto [id, parent] : parent_before_) {
      if (Contains(id)) {
        auto *node = reinterpret_cast<BPlusTreePage *>(Fetch(id)->GetData());
        node->SetParentPageId(parent);
      } else {
        auto *page = tree_->buffer_pool_manager_->FetchPage(id);
        if (page == nullptr) {
          throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to restore a B+ tree child");
        }
        page->WLatch();
        reinterpret_cast<BPlusTreePage *>(page->GetData())->SetParentPageId(parent);
        page->WUnlatch();
        tree_->buffer_pool_manager_->UnpinPage(id, true);
      }
    }
    for (auto id : own_deleted_) {
      transaction_->GetDeletedPageSet()->erase(id);
    }
    ReleaseAll();
  }

  BPLUSTREE_TYPE *tree_;
  Operation operation_;
  std::unique_ptr<Transaction> owned_transaction_;
  Transaction *transaction_;
  std::unique_lock<std::mutex> root_guard_;
  page_id_t root_before_;
  bool root_changed_{false};
  std::unordered_map<page_id_t, HeldPage> held_;
  std::unordered_map<page_id_t, page_id_t> parent_before_;
  std::vector<page_id_t> new_pages_;
  std::vector<page_id_t> retired_;
  std::vector<page_id_t> own_deleted_;
};

INDEX_TEMPLATE_ARGUMENTS
BPLUSTREE_TYPE::BPlusTree(std::string name, BufferPoolManager *buffer_pool_manager, const KeyComparator &comparator,
                          int leaf_max_size, int internal_max_size)
    : index_name_(std::move(name)),
      root_page_id_(INVALID_PAGE_ID),
      buffer_pool_manager_(buffer_pool_manager),
      comparator_(comparator),
      leaf_max_size_(leaf_max_size),
      internal_max_size_(internal_max_size) {}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::IsEmpty() const -> bool { return root_page_id_.load() == INVALID_PAGE_ID; }

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::GetRootPageId() -> page_id_t { return root_page_id_.load(); }

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::IsSafe(BPlusTreePage *page, Operation operation) const -> bool {
  if (operation == Operation::SEARCH) {
    return true;
  }
  if (operation == Operation::INSERT) {
    return page->GetSize() < page->GetMaxSize() - (page->IsLeafPage() ? 1 : 0);
  }
  const int minimum = page->IsRootPage() ? (page->IsLeafPage() ? 1 : 2) : page->GetMinSize();
  // Small-capacity unary internal nodes may need repair before their child.
  return page->GetSize() > std::max(minimum, page->IsLeafPage() ? 0 : 1);
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::FindLeafPage(const KeyType &key, OperationContext &context, bool leftmost) -> Page * {
  const auto root = root_page_id_.load();
  if (root == INVALID_PAGE_ID) {
    return nullptr;
  }
  auto *page = context.Fetch(root);
  auto *node = reinterpret_cast<BPlusTreePage *>(page->GetData());
  if (IsSafe(node, context.operation_)) {
    context.KeepOnly(page->GetPageId());
  }
  while (!node->IsLeafPage()) {
    auto *internal = reinterpret_cast<InternalPage *>(node);
    const auto child = leftmost ? internal->ValueAt(0) : internal->Lookup(key, comparator_);
    page = context.Fetch(child);
    node = reinterpret_cast<BPlusTreePage *>(page->GetData());
    if (IsSafe(node, context.operation_)) {
      context.KeepOnly(page->GetPageId());
    }
  }
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::GetValue(const KeyType &key, std::vector<ValueType> *result, Transaction *transaction) -> bool {
  OperationContext context(this, Operation::SEARCH, transaction);
  auto *page = FindLeafPage(key, context);
  if (page == nullptr) {
    return false;
  }
  ValueType value{};
  bool found = reinterpret_cast<LeafPage *>(page->GetData())->Lookup(key, &value, comparator_);
  if (found) {
    result->push_back(value);
  }
  return found;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Insert(const KeyType &key, const ValueType &value, Transaction *transaction) -> bool {
  for (size_t attempt = 0;; ++attempt) {
    OperationContext context(this, Operation::INSERT, transaction);
    try {
      auto *page = FindLeafPage(key, context);
      if (page == nullptr) {
        StartNewTree(key, value, context);
      } else {
        auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
        ValueType existing{};
        if (leaf->Lookup(key, &existing, comparator_)) {
          context.Commit();
          return false;
        }
        context.Dirty(page);
        leaf->Insert(key, value, comparator_);
        if (leaf->GetSize() == leaf->GetMaxSize()) {
          auto *right_page = SplitLeaf(leaf, context);
          auto *right = reinterpret_cast<LeafPage *>(right_page->GetData());
          InsertIntoParent(leaf, right->KeyAt(0), right, context);
        }
      }
      context.Commit();
      return true;
    } catch (const Exception &error) {
      context.Rollback();
      if (error.GetType() != ExceptionType::OUT_OF_MEMORY || attempt >= 63) {
        throw;
      }
      // Concurrent operations can temporarily occupy all frames. Retry only
      // after dropping this operation's pins and restoring its changes.
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    } catch (...) {
      context.Rollback();
      throw;
    }
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::StartNewTree(const KeyType &key, const ValueType &value, OperationContext &context) {
  auto *page = context.NewPage();
  auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
  leaf->Init(page->GetPageId(), INVALID_PAGE_ID, leaf_max_size_);
  leaf->Insert(key, value, comparator_);
  context.Dirty(page);
  SetRootPageId(page->GetPageId(), context);
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::SplitLeaf(LeafPage *leaf, OperationContext &context) -> Page * {
  auto *page = context.NewPage();
  auto *right = reinterpret_cast<LeafPage *>(page->GetData());
  right->Init(page->GetPageId(), leaf->GetParentPageId(), leaf->GetMaxSize());
  context.Dirty(page);
  leaf->MoveHalfTo(right);
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::SplitInternal(InternalPage *internal, KeyType *separator, OperationContext &context) -> Page * {
  auto *page = context.NewPage();
  auto *right = reinterpret_cast<InternalPage *>(page->GetData());
  right->Init(page->GetPageId(), internal->GetParentPageId(), internal->GetMaxSize());
  context.Dirty(context.Fetch(internal->GetPageId()));
  context.Dirty(page);
  *separator = internal->MoveHalfTo(right);
  for (int i = 0; i < right->GetSize(); ++i) {
    SetChildParent(right->ValueAt(i), page->GetPageId(), context);
  }
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::InsertIntoParent(BPlusTreePage *left, const KeyType &separator, BPlusTreePage *right,
                                      OperationContext &context) {
  if (left->IsRootPage()) {
    auto *page = context.NewPage();
    auto *root = reinterpret_cast<InternalPage *>(page->GetData());
    root->Init(page->GetPageId(), INVALID_PAGE_ID, internal_max_size_);
    root->PopulateNewRoot(left->GetPageId(), separator, right->GetPageId());
    context.Dirty(page);
    SetChildParent(left->GetPageId(), page->GetPageId(), context);
    SetChildParent(right->GetPageId(), page->GetPageId(), context);
    SetRootPageId(page->GetPageId(), context);
    return;
  }
  auto *parent_page = context.Fetch(left->GetParentPageId());
  auto *parent = reinterpret_cast<InternalPage *>(parent_page->GetData());
  context.Dirty(parent_page);
  if (parent->GetSize() < parent->GetMaxSize()) {
    parent->InsertNodeAfter(left->GetPageId(), separator, right->GetPageId());
    SetChildParent(right->GetPageId(), parent->GetPageId(), context);
    return;
  }
  KeyType promoted;
  auto *new_page = SplitInternal(parent, &promoted, context);
  auto *new_parent = reinterpret_cast<InternalPage *>(new_page->GetData());
  auto *recipient = parent->ValueIndex(left->GetPageId()) != -1 ? parent : new_parent;
  recipient->InsertNodeAfter(left->GetPageId(), separator, right->GetPageId());
  SetChildParent(right->GetPageId(), recipient->GetPageId(), context);
  InsertIntoParent(parent, promoted, new_parent, context);
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::SetChildParent(page_id_t child_id, page_id_t parent_id, OperationContext &context) {
  if (context.Contains(child_id)) {
    auto *page = context.Fetch(child_id);
    context.Dirty(page);
    reinterpret_cast<BPlusTreePage *>(page->GetData())->SetParentPageId(parent_id);
    return;
  }
  auto *page = buffer_pool_manager_->FetchPage(child_id);
  if (page == nullptr) {
    throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to reparent B+ tree child");
  }
  page->WLatch();
  try {
    auto *child = reinterpret_cast<BPlusTreePage *>(page->GetData());
    context.parent_before_.try_emplace(child_id, child->GetParentPageId());
    child->SetParentPageId(parent_id);
  } catch (...) {
    page->WUnlatch();
    buffer_pool_manager_->UnpinPage(child_id, false);
    throw;
  }
  page->WUnlatch();
  buffer_pool_manager_->UnpinPage(child_id, true);
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::SetRootPageId(page_id_t new_root_id, OperationContext &context) {
  BUSTUB_ASSERT(context.root_guard_.owns_lock(), "root changes require root handoff protection");
  auto *page = context.Fetch(HEADER_PAGE_ID);
  context.Dirty(page);
  auto *header = static_cast<HeaderPage *>(page);
  page_id_t old_root = INVALID_PAGE_ID;
  bool exists = header->GetRootId(index_name_, &old_root);
  bool updated =
      exists ? header->UpdateRecord(index_name_, new_root_id) : header->InsertRecord(index_name_, new_root_id);
  if (!updated) {
    throw Exception(ExceptionType::OUT_OF_RANGE, "failed to update B+ tree root record");
  }
  context.root_changed_ = true;
  root_page_id_.store(new_root_id);
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Remove(const KeyType &key, Transaction *transaction) {
  for (size_t attempt = 0;; ++attempt) {
    OperationContext context(this, Operation::REMOVE, transaction);
    try {
      auto *page = FindLeafPage(key, context);
      if (page == nullptr) {
        return;
      }
      auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
      ValueType existing{};
      if (!leaf->Lookup(key, &existing, comparator_)) {
        return;
      }
      context.Dirty(page);
      leaf->RemoveAndDeleteRecord(key, comparator_);
      RebalanceAfterDelete(page, context);
      context.Commit();
      return;
    } catch (const Exception &error) {
      context.Rollback();
      if (error.GetType() != ExceptionType::OUT_OF_MEMORY || attempt >= 63) {
        throw;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    } catch (...) {
      context.Rollback();
      throw;
    }
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::RebalanceAfterDelete(Page *page, OperationContext &context) {
  struct Repair {
    page_id_t id_;
    bool needs_second_child_;
  };
  std::vector<Repair> work{{page->GetPageId(), false}};
  while (!work.empty()) {
    auto repair = work.back();
    work.pop_back();
    if (context.IsRetired(repair.id_)) {
      continue;
    }
    auto *current_page = context.Fetch(repair.id_);
    auto *current = reinterpret_cast<BPlusTreePage *>(current_page->GetData());
    if (current->IsRootPage()) {
      AdjustRoot(current_page, context);
      if (root_page_id_.load() != INVALID_PAGE_ID && root_page_id_.load() != repair.id_) {
        work.push_back({root_page_id_.load(), false});
      }
      continue;
    }
    int minimum = repair.needs_second_child_ ? 2 : current->GetMinSize();
    if (current->GetSize() >= minimum) {
      continue;
    }
    const auto parent_id = current->GetParentPageId();
    auto *parent_page = context.Fetch(parent_id);
    auto *parent = reinterpret_cast<InternalPage *>(parent_page->GetData());
    if (parent->GetSize() == 1) {
      work.push_back(repair);
      work.push_back({parent_id, true});
      continue;
    }
    const int index = parent->ValueIndex(repair.id_);
    BUSTUB_ASSERT(index >= 0, "parent must contain the child being repaired");
    std::vector<page_id_t> moved_children;
    page_id_t recipient_id = repair.id_;
    bool borrowed = false;
    for (int adjacent : {index - 1, index + 1}) {
      if (adjacent < 0 || adjacent >= parent->GetSize()) {
        continue;
      }
      auto *sibling_page = context.Fetch(parent->ValueAt(adjacent));
      auto *sibling = reinterpret_cast<BPlusTreePage *>(sibling_page->GetData());
      if (sibling->GetSize() <= sibling->GetMinSize()) {
        continue;
      }
      context.Dirty(current_page);
      context.Dirty(sibling_page);
      context.Dirty(parent_page);
      bool from_left = adjacent < index;
      int boundary = from_left ? index : adjacent;
      if (current->IsLeafPage()) {
        auto *donor = reinterpret_cast<LeafPage *>(sibling);
        auto *recipient = reinterpret_cast<LeafPage *>(current);
        if (from_left) {
          donor->MoveLastToFrontOf(recipient);
          parent->SetKeyAt(boundary, recipient->KeyAt(0));
        } else {
          donor->MoveFirstToEndOf(recipient);
          parent->SetKeyAt(boundary, donor->KeyAt(0));
        }
      } else {
        auto *donor = reinterpret_cast<InternalPage *>(sibling);
        auto *recipient = reinterpret_cast<InternalPage *>(current);
        moved_children.push_back(donor->ValueAt(from_left ? donor->GetSize() - 1 : 0));
        const auto separator = parent->KeyAt(boundary);
        auto new_separator =
            from_left ? donor->MoveLastToFrontOf(recipient, separator) : donor->MoveFirstToEndOf(recipient, separator);
        parent->SetKeyAt(boundary, new_separator);
      }
      borrowed = true;
      break;
    }
    if (!borrowed) {
      int right_index = index == 0 ? 1 : index;
      int adjacent = index == 0 ? 1 : index - 1;
      auto *sibling_page = context.Fetch(parent->ValueAt(adjacent));
      auto *left_page = index == 0 ? current_page : sibling_page;
      auto *right_page = index == 0 ? sibling_page : current_page;
      auto *left = reinterpret_cast<BPlusTreePage *>(left_page->GetData());
      auto *right = reinterpret_cast<BPlusTreePage *>(right_page->GetData());
      context.Dirty(current_page);
      context.Dirty(sibling_page);
      context.Dirty(parent_page);
      recipient_id = left_page->GetPageId();
      if (current->IsLeafPage()) {
        reinterpret_cast<LeafPage *>(right)->MoveAllTo(reinterpret_cast<LeafPage *>(left));
      } else {
        auto *donor = reinterpret_cast<InternalPage *>(right);
        for (int i = 0; i < donor->GetSize(); ++i) {
          moved_children.push_back(donor->ValueAt(i));
        }
        donor->MoveAllTo(reinterpret_cast<InternalPage *>(left), parent->KeyAt(right_index));
      }
      parent->Remove(right_index);
      context.Retire(right_page);
      work.push_back({parent_id, false});
    }
    for (auto child : moved_children) {
      SetChildParent(child, recipient_id, context);
    }
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::AdjustRoot(Page *page, OperationContext &context) {
  auto *root = reinterpret_cast<BPlusTreePage *>(page->GetData());
  if (root->GetSize() >= (root->IsLeafPage() ? 1 : 2)) {
    return;
  }
  page_id_t new_root = INVALID_PAGE_ID;
  if (!root->IsLeafPage() && root->GetSize() == 1) {
    new_root = reinterpret_cast<InternalPage *>(root)->ValueAt(0);
    SetChildParent(new_root, INVALID_PAGE_ID, context);
  }
  SetRootPageId(new_root, context);
  context.Retire(page);
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::SeekIterator(const KeyType &key, bool strict, bool leftmost) -> INDEXITERATOR_TYPE {
  for (;;) {
    OperationContext context(this, Operation::SEARCH, nullptr);
    auto *page = FindLeafPage(key, context, leftmost);
    if (page == nullptr) {
      return End();
    }
    bool restart = false;
    while (page != nullptr) {
      const auto *leaf = reinterpret_cast<const LeafPage *>(page->GetData());
      if (leaf->GetPageId() == INVALID_PAGE_ID) {
        restart = true;
        break;
      }
      int index = leftmost ? 0 : leaf->KeyIndex(key, comparator_);
      if (strict && index < leaf->GetSize() && comparator_(leaf->KeyAt(index), key) == 0) {
        ++index;
      }
      if (index < leaf->GetSize()) {
        MappingType item = leaf->GetItem(index);
        std::function<INDEXITERATOR_TYPE(const KeyType &)> next = [this](const KeyType &last) {
          return SeekIterator(last, true);
        };
        auto *pin = context.ExtractPin(page);
        return INDEXITERATOR_TYPE(buffer_pool_manager_, pin, index, item, std::move(next));
      }
      const auto next_id = leaf->GetNextPageId();
      Page *next_page = nullptr;
      if (next_id != INVALID_PAGE_ID) {
        next_page = buffer_pool_manager_->FetchPage(next_id);
        if (next_page == nullptr) {
          throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to fetch next scan page");
        }
      }
      context.Drop(page->GetPageId());
      page = next_page == nullptr ? nullptr : context.Adopt(next_page, false);
    }
    if (!restart) {
      return End();
    }
  }
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Begin() -> INDEXITERATOR_TYPE { return SeekIterator(KeyType{}, false, true); }

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Begin(const KeyType &key) -> INDEXITERATOR_TYPE { return SeekIterator(key, false); }

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::End() -> INDEXITERATOR_TYPE { return {}; }

/*
 * This method is used for test only
 * Read data from file and insert one by one
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::InsertFromFile(const std::string &file_name, Transaction *transaction) {
  int64_t key;
  std::ifstream input(file_name);
  while (input) {
    input >> key;

    KeyType index_key;
    index_key.SetFromInteger(key);
    RID rid(key);
    Insert(index_key, rid, transaction);
  }
}
/*
 * This method is used for test only
 * Read data from file and remove one by one
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::RemoveFromFile(const std::string &file_name, Transaction *transaction) {
  int64_t key;
  std::ifstream input(file_name);
  while (input) {
    input >> key;
    KeyType index_key;
    index_key.SetFromInteger(key);
    Remove(index_key, transaction);
  }
}

/**
 * This method is used for debug only, You don't need to modify
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Draw(BufferPoolManager *bpm, const std::string &outf) {
  if (IsEmpty()) {
    LOG_WARN("Draw an empty tree");
    return;
  }
  std::ofstream out(outf);
  out << "digraph G {" << std::endl;
  ToGraph(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(root_page_id_)->GetData()), bpm, out);
  out << "}" << std::endl;
  out.flush();
  out.close();
}

/**
 * This method is used for debug only, You don't need to modify
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Print(BufferPoolManager *bpm) {
  if (IsEmpty()) {
    LOG_WARN("Print an empty tree");
    return;
  }
  ToString(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(root_page_id_)->GetData()), bpm);
}

/**
 * This method is used for debug only, You don't need to modify
 * @tparam KeyType
 * @tparam ValueType
 * @tparam KeyComparator
 * @param page
 * @param bpm
 * @param out
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ToGraph(BPlusTreePage *page, BufferPoolManager *bpm, std::ofstream &out) const {
  std::string leaf_prefix("LEAF_");
  std::string internal_prefix("INT_");
  if (page->IsLeafPage()) {
    auto *leaf = reinterpret_cast<LeafPage *>(page);
    // Print node name
    out << leaf_prefix << leaf->GetPageId();
    // Print node properties
    out << "[shape=plain color=green ";
    // Print data of the node
    out << "label=<<TABLE BORDER=\"0\" CELLBORDER=\"1\" CELLSPACING=\"0\" CELLPADDING=\"4\">\n";
    // Print data
    out << "<TR><TD COLSPAN=\"" << leaf->GetSize() << "\">P=" << leaf->GetPageId() << "</TD></TR>\n";
    out << "<TR><TD COLSPAN=\"" << leaf->GetSize() << "\">"
        << "max_size=" << leaf->GetMaxSize() << ",min_size=" << leaf->GetMinSize() << ",size=" << leaf->GetSize()
        << "</TD></TR>\n";
    out << "<TR>";
    for (int i = 0; i < leaf->GetSize(); i++) {
      out << "<TD>" << leaf->KeyAt(i) << "</TD>\n";
    }
    out << "</TR>";
    // Print table end
    out << "</TABLE>>];\n";
    // Print Leaf node link if there is a next page
    if (leaf->GetNextPageId() != INVALID_PAGE_ID) {
      out << leaf_prefix << leaf->GetPageId() << " -> " << leaf_prefix << leaf->GetNextPageId() << ";\n";
      out << "{rank=same " << leaf_prefix << leaf->GetPageId() << " " << leaf_prefix << leaf->GetNextPageId() << "};\n";
    }

    // Print parent links if there is a parent
    if (leaf->GetParentPageId() != INVALID_PAGE_ID) {
      out << internal_prefix << leaf->GetParentPageId() << ":p" << leaf->GetPageId() << " -> " << leaf_prefix
          << leaf->GetPageId() << ";\n";
    }
  } else {
    auto *inner = reinterpret_cast<InternalPage *>(page);
    // Print node name
    out << internal_prefix << inner->GetPageId();
    // Print node properties
    out << "[shape=plain color=pink ";  // why not?
    // Print data of the node
    out << "label=<<TABLE BORDER=\"0\" CELLBORDER=\"1\" CELLSPACING=\"0\" CELLPADDING=\"4\">\n";
    // Print data
    out << "<TR><TD COLSPAN=\"" << inner->GetSize() << "\">P=" << inner->GetPageId() << "</TD></TR>\n";
    out << "<TR><TD COLSPAN=\"" << inner->GetSize() << "\">"
        << "max_size=" << inner->GetMaxSize() << ",min_size=" << inner->GetMinSize() << ",size=" << inner->GetSize()
        << "</TD></TR>\n";
    out << "<TR>";
    for (int i = 0; i < inner->GetSize(); i++) {
      out << "<TD PORT=\"p" << inner->ValueAt(i) << "\">";
      if (i > 0) {
        out << inner->KeyAt(i);
      } else {
        out << " ";
      }
      out << "</TD>\n";
    }
    out << "</TR>";
    // Print table end
    out << "</TABLE>>];\n";
    // Print Parent link
    if (inner->GetParentPageId() != INVALID_PAGE_ID) {
      out << internal_prefix << inner->GetParentPageId() << ":p" << inner->GetPageId() << " -> " << internal_prefix
          << inner->GetPageId() << ";\n";
    }
    // Print leaves
    for (int i = 0; i < inner->GetSize(); i++) {
      auto child_page = reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(inner->ValueAt(i))->GetData());
      ToGraph(child_page, bpm, out);
      if (i > 0) {
        auto sibling_page = reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(inner->ValueAt(i - 1))->GetData());
        if (!sibling_page->IsLeafPage() && !child_page->IsLeafPage()) {
          out << "{rank=same " << internal_prefix << sibling_page->GetPageId() << " " << internal_prefix
              << child_page->GetPageId() << "};\n";
        }
        bpm->UnpinPage(sibling_page->GetPageId(), false);
      }
    }
  }
  bpm->UnpinPage(page->GetPageId(), false);
}

/**
 * This function is for debug only, you don't need to modify
 * @tparam KeyType
 * @tparam ValueType
 * @tparam KeyComparator
 * @param page
 * @param bpm
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ToString(BPlusTreePage *page, BufferPoolManager *bpm) const {
  if (page->IsLeafPage()) {
    auto *leaf = reinterpret_cast<LeafPage *>(page);
    std::cout << "Leaf Page: " << leaf->GetPageId() << " parent: " << leaf->GetParentPageId()
              << " next: " << leaf->GetNextPageId() << std::endl;
    for (int i = 0; i < leaf->GetSize(); i++) {
      std::cout << leaf->KeyAt(i) << ",";
    }
    std::cout << std::endl;
    std::cout << std::endl;
  } else {
    auto *internal = reinterpret_cast<InternalPage *>(page);
    std::cout << "Internal Page: " << internal->GetPageId() << " parent: " << internal->GetParentPageId() << std::endl;
    for (int i = 0; i < internal->GetSize(); i++) {
      std::cout << internal->KeyAt(i) << ": " << internal->ValueAt(i) << ",";
    }
    std::cout << std::endl;
    std::cout << std::endl;
    for (int i = 0; i < internal->GetSize(); i++) {
      ToString(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(internal->ValueAt(i))->GetData()), bpm);
    }
  }
  bpm->UnpinPage(page->GetPageId(), false);
}

template class BPlusTree<GenericKey<4>, RID, GenericComparator<4>>;
template class BPlusTree<GenericKey<8>, RID, GenericComparator<8>>;
template class BPlusTree<GenericKey<16>, RID, GenericComparator<16>>;
template class BPlusTree<GenericKey<32>, RID, GenericComparator<32>>;
template class BPlusTree<GenericKey<64>, RID, GenericComparator<64>>;

}  // namespace bustub
