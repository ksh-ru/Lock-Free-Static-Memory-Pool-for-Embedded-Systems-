/* ************* 專案名稱 ************** */
/* ****** 嵌入式無鎖靜態記憶體池 (Lock-Free Static Memory Pool for Embedded Systems) ****** */

/* ************* 專案情境設定 ************* */
/* 在 Windows 上模擬一塊微控制器 (MCU) 的環境。程式啟動時，只能宣告一塊大小為 1MB 的靜態全域陣列（模擬晶片上的 SRAM）。 */
/* 專案的所有記憶體分配與回收，都必須在這塊 1MB 的陣列內部進行，嚴格禁止在執行期間呼叫作業系統的 malloc 或 new。 */
/* 這個型別只能宣告為全域/靜態物件 */

/* ************* 核心功能與規格 ************* */
/* 靜態預分配 (Static Pre-allocation)： 使用 std::array<uint8_t, 1024 * 1024> 作為底層儲存空間，確保零系統呼叫延遲。 */
/* 定長區塊管理 (Fixed-size Blocks)： 實作多個不同大小的記憶體池（例如 16 Bytes, 32 Bytes, 64 Bytes）。這能解決記憶體碎片化問題，且分配與回收的時間複雜度必須為絕對的 O(1)。 */
/* 侵入式空閒串列 (Intrusive Free List)： 利用未使用的記憶體區塊本身來儲存「下一個空閒區塊」的指標，不額外消耗記憶體來維護資料結構。*/
/* 強制記憶體對齊 (Memory Alignment)： 提供介面確保回傳的記憶體位址是 4-byte 或 8-byte 對齊，以模擬 ARM Cortex-M 等硬體架構的嚴格對齊要求。*/
/* 無鎖併發控制 (Lock-Free Thread Safety)： 使用 C++11 <atomic> 實作無鎖機制（如利用 CAS - Compare-And-Swap 指令）來保護 Free List，確保在多執行緒（模擬硬體中斷）下依然安全且無延遲。*/

/* ====== 建立時執行 MyClass* obj = new (MyPool) MyClass ====== */
/* ======================================================= */
/* =================== 刪除時執行兩步驟 =================== */
/* ============ STEP 1. obj->~MyClass() ================== */
/* ============ STEP 2. MyPool.deallocate(obj) =========== */

#pragma once
#include <array>
#include <cstddef>
#include <atomic>
#include <cstdint>
#include <cassert>
#include <memory>
#include <new>
#include <utility>

template <size_t POOL_SIZE, size_t BLOCK_SIZE>
class MemoryPool
{
private:
	// 宣告空陣列
	alignas(8) std::array<uint8_t, POOL_SIZE> arr;

	// 管理下一個節點的指向
	struct FreeNode
	{
		FreeNode *next;
	};

	static_assert(POOL_SIZE > 0, "POOL_SIZE 不能為 0");
	static_assert(BLOCK_SIZE >= sizeof(FreeNode), "BLOCK_SIZE 要大於 Freenode 的 size");
	static_assert(POOL_SIZE % BLOCK_SIZE == 0, "POOL_SIZE 要是 BLOCK_SIZE 的整數倍");
	static_assert(BLOCK_SIZE % 8 == 0, "BLOCK_SIZE 要是 8 的整數倍"); // 要讓每一塊都 8-byte 對齊

	// 頭節點
	std::atomic<FreeNode*> head;

	// 統計變數
	std::atomic<size_t> allocCount{0};
	std::atomic<size_t> allocCount_max{0};

public:
	// 建構子
	MemoryPool();


	// 借出空間
	void *allocate() noexcept;


	// 歸還空間
	void deallocate(void *ptr) noexcept;


	// 獲取容量
	static constexpr size_t capacity(){
		return POOL_SIZE / BLOCK_SIZE;
	}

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
		size_t alcnt = allocCount.load(std::memory_order_relaxed);
		assert(alcnt <= alcnt_max && alcnt_max <= capacity());     // Warning: 此斷言僅在單執行緒情境下成立
		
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
	head.store(reinterpret_cast<FreeNode *>(&arr[0]), std::memory_order_relaxed);
	FreeNode *curr = head.load(std::memory_order_relaxed);
	for (size_t i = BLOCK_SIZE; i < POOL_SIZE; i += BLOCK_SIZE)
	{
		curr->next = reinterpret_cast<FreeNode *>(&arr[i]);
		curr = curr->next;
	}
	curr->next = nullptr;
}


// 借出空間
template <size_t POOL_SIZE, size_t BLOCK_SIZE>
void* MemoryPool<POOL_SIZE, BLOCK_SIZE>::allocate() noexcept
{
	FreeNode *node;
	node = head.load(std::memory_order_acquire);
	while (node != nullptr && !head.compare_exchange_weak(node, node->next, std::memory_order_acquire, std::memory_order_acquire)){}
	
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
		FreeNode *node = reinterpret_cast<FreeNode *>(ptr);
		FreeNode *old_head = head.load(std::memory_order_relaxed);
		node->next = old_head;
		while (!head.compare_exchange_weak(old_head, node, std::memory_order_release, std::memory_order_relaxed))
		{
			node->next = old_head;
		}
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
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // Boom 測試已證明例外路徑正確回收,此為 GCC 對模板 placement delete 的誤報
template <typename T, typename MyPool, typename... Args>
PoolPtr<T, PoolDeleter<T, MyPool>> makeUnique(MyPool& pool, Args&&... args){
	T* p = new (pool) T(std::forward<Args>(args)...);    // placement new 在指定pool上儲存資料 (將 args... 傳入 T 的建構函數); 使用 new(pool) 建構才能在丟回異常時自動回收 (placement delete)，使用 new(mem) 的話則無法
	return PoolPtr<T, PoolDeleter<T, MyPool>>(p, PoolDeleter<T, MyPool>{&pool});  // 傳入 pool 才能在刪除時在正確的 pool 中自動釋放位址	
}
#pragma GCC diagnostic pop