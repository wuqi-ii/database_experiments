/**
 * index_iterator.cpp
 */
#include "storage/index/index_iterator.h"

#include <utility>

#include "common/exception.h"

namespace bustub {

INDEX_TEMPLATE_ARGUMENTS
INDEXITERATOR_TYPE::IndexIterator(BufferPoolManager *buffer_pool_manager, Page *leaf_page, int index)
    : buffer_pool_manager_(buffer_pool_manager), index_(index) {
  if (leaf_page != nullptr) {
    AdoptPage(leaf_page);
    SkipExhaustedLeaves();
  }
}

INDEX_TEMPLATE_ARGUMENTS
INDEXITERATOR_TYPE::IndexIterator(BufferPoolManager *buffer_pool_manager, Page *leaf_page, int index, MappingType item,
                                  std::function<IndexIterator(const KeyType &)> next)
    : buffer_pool_manager_(buffer_pool_manager), index_(index), item_(std::move(item)), next_(std::move(next)) {
  AdoptPage(leaf_page);
}

INDEX_TEMPLATE_ARGUMENTS
void INDEXITERATOR_TYPE::AdoptPage(Page *page) {
  page_.reset(page, [bpm = buffer_pool_manager_](Page *pinned) {
    const auto id = pinned->GetPageId();
    pinned->RLatch();
    const auto *leaf = reinterpret_cast<const LeafPage *>(pinned->GetData());
    const bool retired = leaf->GetPageId() == INVALID_PAGE_ID;
    pinned->RUnlatch();
    bpm->UnpinPage(id, false);
    if (retired) {
      bpm->DeletePage(id);
    }
  });
}

INDEX_TEMPLATE_ARGUMENTS
void INDEXITERATOR_TYPE::SkipExhaustedLeaves() {
  while (page_ != nullptr) {
    page_->RLatch();
    if (index_ < Leaf()->GetSize()) {
      item_ = Leaf()->GetItem(index_);
      page_->RUnlatch();
      return;
    }
    const auto next_id = Leaf()->GetNextPageId();
    page_->RUnlatch();
    page_.reset();
    index_ = 0;
    if (next_id == INVALID_PAGE_ID) {
      return;
    }
    auto *next = buffer_pool_manager_->FetchPage(next_id);
    if (next == nullptr) {
      throw Exception(ExceptionType::OUT_OF_MEMORY, "failed to fetch the next B+ tree leaf");
    }
    AdoptPage(next);
  }
}

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::IsEnd() -> bool { return page_ == nullptr; }

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator*() -> const MappingType & {
  if (IsEnd()) {
    throw Exception(ExceptionType::OUT_OF_RANGE, "cannot dereference the end of a B+ tree scan");
  }
  return item_;
}

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator++() -> INDEXITERATOR_TYPE & {
  if (!IsEnd()) {
    if (next_) {
      const KeyType key = item_.first;
      // The cached item survives releasing the pin. Seek under fresh page
      // latches so scans never wait for a sibling while holding a leaf latch.
      page_.reset();
      *this = next_(key);
    } else {
      ++index_;
      SkipExhaustedLeaves();
    }
  }
  return *this;
}

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator==(const IndexIterator &itr) const -> bool {
  if (page_ == nullptr || itr.page_ == nullptr) {
    return page_ == itr.page_;
  }
  return buffer_pool_manager_ == itr.buffer_pool_manager_ && page_ == itr.page_ && index_ == itr.index_;
}

template class IndexIterator<GenericKey<4>, RID, GenericComparator<4>>;
template class IndexIterator<GenericKey<8>, RID, GenericComparator<8>>;
template class IndexIterator<GenericKey<16>, RID, GenericComparator<16>>;
template class IndexIterator<GenericKey<32>, RID, GenericComparator<32>>;
template class IndexIterator<GenericKey<64>, RID, GenericComparator<64>>;

}  // namespace bustub
