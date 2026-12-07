//===----------------------------------------------------------------------===//
//
//                         CMU-DB Project (15-445/645)
//                         ***DO NO SHARE PUBLICLY***
//
// Identification: src/include/index/index_iterator.h
//
// Copyright (c) 2018, Carnegie Mellon University Database Group
//
//===----------------------------------------------------------------------===//
/**
 * index_iterator.h
 * For range scan of b+ tree
 */
#pragma once

#include <functional>
#include <memory>

#include "storage/page/b_plus_tree_leaf_page.h"

namespace bustub {

#define INDEXITERATOR_TYPE IndexIterator<KeyType, ValueType, KeyComparator>

INDEX_TEMPLATE_ARGUMENTS
class IndexIterator {
 public:
  IndexIterator() = default;
  // Takes ownership of the caller's pin on leaf_page.
  IndexIterator(BufferPoolManager *buffer_pool_manager, Page *leaf_page, int index);

  // The tree supplies a cached item and a lock-coupled seek for the next key.
  IndexIterator(BufferPoolManager *buffer_pool_manager, Page *leaf_page, int index, MappingType item,
                std::function<IndexIterator(const KeyType &)> next);

  auto IsEnd() -> bool;

  auto operator*() -> const MappingType &;

  auto operator++() -> IndexIterator &;

  auto operator==(const IndexIterator &itr) const -> bool;

  auto operator!=(const IndexIterator &itr) const -> bool { return !(*this == itr); }

 private:
  using LeafPage = BPlusTreeLeafPage<KeyType, ValueType, KeyComparator>;

  void AdoptPage(Page *page);
  void SkipExhaustedLeaves();
  auto Leaf() const -> const LeafPage * { return reinterpret_cast<const LeafPage *>(page_->GetData()); }

  BufferPoolManager *buffer_pool_manager_{nullptr};
  // Copies share one buffer-pool pin but advance their own index.
  std::shared_ptr<Page> page_;
  int index_{0};
  MappingType item_{};
  std::function<IndexIterator(const KeyType &)> next_;
};

}  // namespace bustub
