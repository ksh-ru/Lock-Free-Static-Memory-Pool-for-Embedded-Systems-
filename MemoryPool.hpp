/* ************* 專案名稱 ************** */
/* ****** 嵌入式無鎖靜態記憶體池 (Lock-Free Static Memory Pool for Embedded Systems) ****** */

/* ************* 專案情境設定 ************* */
/* 在 Windows 上模擬一塊微控制器 (MCU) 的環境。嚴格禁止在執行期間呼叫作業系統的 malloc 或 new。這個型別只能宣告為全域/靜態物件。 */

/* ************* 核心功能與規格 ************* */
/* 靜態預分配 (Static Pre-allocation)： 使用 std::array`<uint8_t, POOL_SIZE>` 作為底層儲存空間，確保零系統呼叫延遲。 */
/* 定長區塊管理 (Fixed-size Blocks)： 自定義記憶體池的大小。且分配與回收的時間複雜度必須為絕對的 O(1)。 */
/* 侵入式空閒串列 (Intrusive Free List)： 利用未使用的記憶體區塊本身來儲存「下一個空閒區塊」的索引，不額外消耗記憶體來維護資料結構 */
/* 強制記憶體對齊 (Memory Alignment)： 提供介面確保回傳的記憶體位址是 4-byte 或 8-byte 對齊，以模擬 ARM Cortex-M 等硬體架構的嚴格對齊要求 */
/* 無鎖併發控制 (Lock-Free Thread Safety)： 使用 C++11 `<atomic>` 實作無鎖機制（如利用 CAS - Compare-And-Swap 指令）來保護 Free List，確保在多執行緒（模擬硬體中斷）下依然安全且無延遲 */

#pragma once
#include <array>
#include <cstddef>
#include <atomic>
#include <cstdint>
#include <cassert>
#include <memory>
#include <new>
#include <utility>

struct TaggedIndex{
	static constexpr uint64_t NULL_IDX = 0xFFFF;
	static constexpr uint64_t VERSION_BITS = 48;
	static constexpr uint64_t INDEX_BITS = 16;

	static constexpr uint64_t VERSION_MASK = (uint64_t{1} << VERSION_BITS) - 1;
	static constexpr uint64_t INDEX_MASK = (uint64_t{1} << INDEX_BITS) - 1;

	static constexpr uint64_t pack(uint64_t index, uint64_t version) noexcept{
		return ((version & VERSION_MASK) << INDEX_BITS) | (index & INDEX_MASK);
	}

	static constexpr uint64_t unpackIndex(uint64_t handle) noexcept{
		return handle & INDEX_MASK;
	}

	static constexpr uint64_t unpackVersion(uint64_t handle) noexcept{
		return (handle >> INDEX_BITS) & VERSION_MASK;
	}
};

static_assert(TaggedIndex::unpackIndex(TaggedIndex::pack(5, 100)) == 5, "pack/unpack index 往返失敗");
static_assert(TaggedIndex::unpackVersion(TaggedIndex::pack(5, 100)) == 100, "pack/unpack version 往返失敗");
static_assert(TaggedIndex::unpackIndex(TaggedIndex::pack(TaggedIndex::NULL_IDX, 0)) == TaggedIndex::NULL_IDX, "NULL_IDX pack/unpack index 往返失敗");

template <size_t POOL_SIZE, size_t BLOCK_SIZE>
class MemoryPool
{
public:
	// 獲取容量
	static constexpr size_t capacity(){
		return POOL_SIZE / BLOCK_SIZE;
	}
	
private:
	// 宣告空陣列
	alignas(8) std::array<uint8_t, POOL_SIZE> arr;

	// 管理下一個節點的指向
	struct FreeNode
	{
		std::atomic<uint64_t> next_index;
	};

	static_assert(POOL_SIZE > 0, "POOL_SIZE 不能為 0");
	static_assert(BLOCK_SIZE >= sizeof(FreeNode), "BLOCK_SIZE 不可小於 Freenode 的 size");
	static_assert(POOL_SIZE % BLOCK_SIZE == 0, "POOL_SIZE 要是 BLOCK_SIZE 的整數倍");
	static_assert(BLOCK_SIZE % 8 == 0, "BLOCK_SIZE 要是 8 的整數倍"); // 要讓每一塊都 8-byte 對齊
	static_assert(TaggedIndex::NULL_IDX > capacity(), "capacity 不可與 NULL_IDX 保留值衝突");

	// 頭節點
	std::atomic<uint64_t> head;

	// 統計變數
	std::atomic<size_t> allocCount{0};
	std::atomic<size_t> allocCount_max{0};

	FreeNode* indexToPtr(uint64_t index) const noexcept{
		assert(index < capacity());

		uint64_t targetAddr = reinterpret_cast<uint64_t>(&arr[0]) + (index * BLOCK_SIZE);
		return reinterpret_cast<FreeNode*>(targetAddr);
	}

	uint64_t ptrToIndex(FreeNode* ptr) const noexcept{
		uint64_t bytePtr = reinterpret_cast<uint64_t>(ptr);
		uint64_t offset = bytePtr - reinterpret_cast<uint64_t>(&arr[0]);
		assert(offset % BLOCK_SIZE == 0);

		uint64_t targetIndex = offset / BLOCK_SIZE;
		assert(targetIndex < capacity());

		return targetIndex;
	}

public:
	// 建構子
	MemoryPool();


	// 借出空間
	void *allocate() noexcept;


	// 歸還空間
	void deallocate(void *ptr) noexcept;

	static constexpr size_t blocksize(){
		return BLOCK_SIZE;
	}


	// 統計介面
	size_t used() const noexcept{
		size_t alcnt = allocCount.load(std::memory_order_relaxed);  // 單純計數無視順序，增加效能
		assert(alcnt <= capacity());

		return alcnt;
	}

	size_t available() const noexcept{                    // 回傳的是呼叫瞬間，僅供監控與診斷。不可用於控制流程
		return capacity() - used();
	}

	size_t peakUsage() const noexcept{
		size_t alcnt_max = allocCount_max.load(std::memory_order_relaxed);
		
		return alcnt_max;
	}


	// 禁制複製與搬移
	MemoryPool(const MemoryPool&) = delete;              // 拷貝建構子
	MemoryPool& operator=(const MemoryPool&) = delete;   // 拷貝賦值
	MemoryPool(MemoryPool&&) = delete;                   // 搬移建構子
	MemoryPool& operator=(MemoryPool&&) = delete;        // 搬移賦值
};

// 建構子
template <size_t POOL_SIZE, size_t BLOCK_SIZE>
MemoryPool<POOL_SIZE, BLOCK_SIZE>::MemoryPool()
{
	head.store(TaggedIndex::pack(0, 0), std::memory_order_relaxed);  // 改成使用 TaggedIndex::pack(index, version) 來儲存 Freenode 資訊，用版本號更新防止 ABA
	FreeNode* curr = indexToPtr(TaggedIndex::unpackIndex(head.load(std::memory_order_relaxed)));
	for (size_t index = 1; index < capacity(); index++)
	{
		curr->next_index.store(index, std::memory_order_relaxed);
		uint64_t next = curr->next_index.load(std::memory_order_relaxed);
		curr = indexToPtr(next);
	}
	curr->next_index = TaggedIndex::NULL_IDX;
}


// 借出空間
template <size_t POOL_SIZE, size_t BLOCK_SIZE>
void* MemoryPool<POOL_SIZE, BLOCK_SIZE>::allocate() noexcept
{
	FreeNode* node = nullptr;
	uint64_t head_handle = head.load(std::memory_order_acquire);
	
	while (true){   // 因為每次都需要拆包才能進行 CAS，所以不能依賴 compare_exchange_weak 的自動更新的功能，因此採用 while(true) 迴圈拆包
		uint64_t head_version = TaggedIndex::unpackVersion(head_handle);
		uint64_t head_index = TaggedIndex::unpackIndex(head_handle);

		if(head_index != TaggedIndex::NULL_IDX){
			node = indexToPtr(head_index);
			uint64_t next = node->next_index.load(std::memory_order_relaxed);
			uint64_t new_handle = TaggedIndex::pack(next, head_version + 1); // 每次成功修改 head 都將版本號 +1。阻擋 ABA

			if(head.compare_exchange_weak(head_handle, new_handle, std::memory_order_acquire, std::memory_order_acquire)) // CAS 成功就跳出迴圈
				break;
		}else{
			return nullptr;
		}
	}

	if(node != nullptr){
		size_t alcnt = allocCount.fetch_add(1, std::memory_order_relaxed) + 1;
		size_t old_max = allocCount_max.load(std::memory_order_relaxed);
		while(old_max < alcnt && !allocCount_max.compare_exchange_weak(old_max, alcnt, std::memory_order_relaxed,std::memory_order_relaxed)){}     // 更新 peakUsage()
	}

	return node;
}

// 歸還空間
template <size_t POOL_SIZE, size_t BLOCK_SIZE>
void MemoryPool<POOL_SIZE, BLOCK_SIZE>::deallocate(void *ptr) noexcept
{
	if(ptr != nullptr){
		FreeNode* node = reinterpret_cast<FreeNode*>(ptr);
		uint64_t old_head_handle = head.load(std::memory_order_relaxed);
		uint64_t new_handle;
		do{
			node->next_index.store(TaggedIndex::unpackIndex(old_head_handle), std::memory_order_relaxed);
			uint64_t self_index = ptrToIndex(node);
			new_handle = TaggedIndex::pack(self_index, TaggedIndex::unpackVersion(old_head_handle) + 1); // 每次成功修改 head 都將版本號 +1,使 CAS 能分辨, 阻擋 ABA
		} while (!head.compare_exchange_weak(old_head_handle, new_handle, std::memory_order_release, std::memory_order_relaxed));
		allocCount.fetch_sub(1, std::memory_order_relaxed);
	}
}

// 重載new delete
template <size_t pool_size, size_t block_size>
void* operator new(size_t size, MemoryPool<pool_size, block_size>& pool) noexcept
{
	assert(size <= pool.blocksize());
	return pool.allocate();
}

template <size_t pool_size, size_t block_size>
void operator delete(void* ptr, MemoryPool<pool_size, block_size>& pool) noexcept
{
	pool.deallocate(ptr);
}


 // 將刪除的兩步驟包成 Deleter ，並在 unique_ptr 中使用，讓使用者不用手動刪除
template <typename T, typename MyPool>
struct PoolDeleter{        
	MyPool* pool;
	void operator()(T* p) const {
		p->~T();
		pool->deallocate(p);
	}
};


template <typename T, typename Deleter>
using PoolPtr = std::unique_ptr<T, Deleter>;

// 根據自定義 Deleter 來設計 RAII 功能
#if defined(__GNUC__) && __GNUC__ >= 11
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // Boom 測試已證明例外路徑正確回收,此為 GCC 對模板 placement delete 的誤報
#endif
template <typename T, typename MyPool, typename... Args>
PoolPtr<T, PoolDeleter<T, MyPool>> makeUnique(MyPool& pool, Args&&... args){
	T* p = new (pool) T(std::forward<Args>(args)...);    // placement new 在指定pool上儲存資料 (將 args... 傳入 T 的建構函數); 使用 new(pool) 建構才能在丟回異常時自動回收 (placement delete)，使用 new(mem) 的話則無法
	return PoolPtr<T, PoolDeleter<T, MyPool>>(p, PoolDeleter<T, MyPool>{&pool});  // 傳入 pool 才能在刪除時在正確的 pool 中自動釋放位址	
}
#if defined(__GNUC__) && __GNUC__ >= 11
#pragma GCC diagnostic pop
#endif