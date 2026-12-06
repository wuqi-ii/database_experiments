/**
 * index_iterator.cpp
 */
#include "storage/index/index_iterator.h"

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
void INDEXITERATOR_TYPE::AdoptPage(Page *page) {
  page_.reset(page, [bpm = buffer_pool_manager_](Page *pinned) {
    const auto page_id = pinned->GetPageId();
    const auto *leaf = reinterpret_cast<const LeafPage *>(pinned->GetData());
    const bool retired = leaf->GetPageId() == INVALID_PAGE_ID;
    bpm->UnpinPage(page_id, false);
    // A scan may hold the last pin on a leaf already unlinked by deletion.
    if (retired) {
      bpm->DeletePage(page_id);
    }
  });
}

INDEX_TEMPLATE_ARGUMENTS
void INDEXITERATOR_TYPE::SkipExhaustedLeaves() {
  while (page_ != nullptr && index_ >= Leaf()->GetSize()) {
    const auto next_id = Leaf()->GetNextPageId();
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
  return Leaf()->GetItem(index_);
}

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator++() -> INDEXITERATOR_TYPE & {
  if (!IsEnd()) {
    ++index_;
    SkipExhaustedLeaves();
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
