[English](./README.md) | [繁體中文](./README.zh-TW.md)

# 嵌入式無鎖靜態記憶體池 (Lock-Free Static Memory Pool for Embedded Systems)

![CI](https://github.com/ksh-ru/Lock-Free-Static-Memory-Pool-for-Embedded-Systems-/actions/workflows/ci.yml/badge.svg)

## 專案情境設定

* 在 Windows 上模擬一塊微控制器 (MCU) 的環境。嚴格禁止在執行期間呼叫作業系統的 malloc 或 new。這個型別只能宣告為全域/靜態物件。

## 核心功能與規格

* 靜態預分配 (Static Pre-allocation)： 使用 `std::array<uint8_t, POOL_SIZE>` 作為底層儲存空間，確保零系統呼叫延遲。
* 定長區塊管理 (Fixed-size Blocks)： 自定義記憶體池的大小。且分配與回收的時間複雜度必須為絕對的 O(1)。
* 侵入式空閒串列 (Intrusive Free List)： 利用未使用的記憶體區塊本身來儲存「下一個空閒區塊」的索引，不額外消耗記憶體來維護資料結構
* 強制記憶體對齊 (Memory Alignment)： 提供介面確保回傳的記憶體位址是 4-byte 或 8-byte 對齊，以模擬 ARM Cortex-M 等硬體架構的嚴格對齊要求
* 無鎖併發控制 (Lock-Free Thread Safety)： 使用 C++11 `<atomic>` 實作無鎖機制（如利用 CAS - Compare-And-Swap 指令）來保護 Free List，確保在多執行緒（模擬硬體中斷）下依然安全且無延遲

## Quick Start

```cpp
#include "MemoryPool.hpp"

// 池子必須宣告為全域或 static(1MB 陣列放不進 stack)
static MemoryPool<1024, 32> pool;   // 1024 bytes 分成 32 塊，每塊 32 bytes。可自定義 MemoryPool<POOL_SIZE, BLOCK_SIZE>

int main() {
    // 方式一:RAII(推薦)
    auto p = makeUnique<MyClass>(pool, arg1, arg2);
    if (!p) { /* 池子已滿 */ }
    // 離開作用域自動解構 + 歸還

    // 方式二:手動管理
    void* mem = pool.allocate();
    if (mem == nullptr) { /* 池子已滿 */ }
    pool.deallocate(mem);
}
```

### MemoryPool<POOL_SIZE, BLOCK_SIZE>

| 簽章 | 說明 | 備註 |
| --- | --- | --- |
| `void* allocate() noexcept` | 取得一個區塊 | 池子耗盡時回傳 `nullptr`，不丟例外。O(1)、thread-safe |
| `void deallocate(void* p) noexcept` | 歸還區塊 | `nullptr` 為 no-op。傳入非本池的指標為 UB |
| `static constexpr size_t capacity()` | 總區塊數 | 編譯期常數 |
| `static constexpr size_t blocksize()` | 每塊 bytes 數 | 編譯期常數 |
| `size_t used() const noexcept` | 目前配出的塊數 | 快照，僅供診斷 |
| `size_t available() const noexcept` | 剩餘塊數 | 同上 |
| `size_t peakUsage() const noexcept` | 歷史最高用量 | 只增不減 |

```cpp
// ❌ 錯誤:used() 是快照，檢查與配置之間可能被其他執行緒插隊
if (pool.available() > 0) {
    void* p = pool.allocate();
    *p = ...;              // p 可能是 nullptr
}

// ✅ 正確:唯一可靠的方式是檢查 allocate 的回傳值
void* p = pool.allocate();
if (p != nullptr) { ... }
```

### 工具

| 簽章 | 說明 |
| --- | --- |
| `makeUnique<T>(pool, args...)` | 在指定池中建構型別 T 的物件，回傳自動歸還的 `unique_ptr`。池滿時回傳空指標 |
| `new (pool) T(args...)` | placement new，在指定池中建立型別 T 的物件。建構子丟例外時記憶體自動回收 |

#### 建置與測試

| 用途 | CMake instruction |
| --- | --- |
| 建置 | `cmake -B build && cmake --build build` |
| 執行測試 | `cd build && ctest --output-on-failure` |
| 執行 benchmark | `cmake --build build --target benchmark && ./build/benchmark` |

#### 各用途的編譯旗標(供手動編譯參考)

| 用途 | Flag |
| --- | --- |
| 功能測試 | `-O0 -g -Wall -Wextra -Wshadow` |
| ThreadSanitizer (要在 Linux 環境下) | `-O1 -g -fsanitize=thread` |
| Benchmark | `-O2` |

## 架構

```text
head (uint64_t):
┌────────────────────────┬──────────────┐
│   version  48 bits     │ index 16 bits│
└────────────────────────┴──────────────┘

arr: [ block0 ][ block1 ][ block2 ][ block3 ]
head ─→ idx 0 ─next_index→ idx 1 ─→ ... ─→ NULL_IDX (0xFFFF)
        (未使用的塊，前 8 bytes 存下一個空閒塊的「索引」(型別為 std::atomic<uint64_t>))
```

## Memory Order 分析

| 操作 | order | 理由 |
| --- | --- | --- |
| allocate 初始 load | acquire | 後續會讀取 node->next_index，需與 deallocate 的 release 配對 |
| allocate CAS | acquire / acquire | 取得區塊;失敗後重試仍需讀 node->next_index |
| deallocate 初始 load | relaxed | 只取值不解引用 |
| deallocate CAS | release | 發布 node->next_index 的寫入 |
| 統計計數器 | relaxed | 不參與同步 |

* 逐項選用最小必要的 memory order，而非一律採用預設的 seq_cst。

## ABA 問題:發現、分析與修復

### 重現

壓力測試(8 執行緒、8 塊區塊的池子、每執行緒 100 萬次 allocate/deallocate)在 allocate() 的 CAS 迴圈中發生 Segmentation fault:

![ABA_error_image1](./docs/ABA_error_image1.png)

除錯器顯示 node = 0x5。這不是合法的記憶體位址(合法的位址應該為8的倍數)，而是某條執行緒寫入的 thread_id —— 證明 free list 中混入了一個正在被當作資料使用的區塊。

![ABA_error_image2](./docs/ABA_error_image2.png)
![ABA_error_image3](./docs/ABA_error_image3.png)

### 根因

CAS 只比較指標的「值」，無法分辨「原本的 X」與「被取出後又放回的 X」:

1. 執行緒 A 讀取 head == X，取得 X->next == Y，此時被中斷
2. 執行緒 B 取走 X、取走 Y，再歸還 X。此時 head == X，但 Y 正被 B 使用中
3. A 恢復執行，CAS 比較 head 仍為 X → 判定成功 → 將 head 設為 Y (因為 A 不知道 Y 被 B 取走了)
4. 下一個 allocate() 取得 Y —— Y 同時屬於兩條執行緒

被重複配置的區塊，其前 8 bytes(next_index 所在位置)被使用端當作資料覆寫，free list 隨即指向非法位址。

### 為何本專案特別容易觸發

所有區塊來自固定的靜態陣列，位址會被高頻重複使用。相較之下，一般 heap 配置器因位址不易立即重用，ABA 的觸發機率顯著較低。

### 修復

* 方案:head 從 atomic<FreeNode*> 改為 atomic<uint64_t>，打包 16-bit Index + 48-bit Version
* 每次成功修改 head, Version +1，使 CAS 能分辨「原本的 X」與「取出後放回的 X」
* 指標方案(高 16 bits 存 Version)僅剩 16 bits，微秒等級即繞回一輪;本專案所有區塊位於同一靜態陣列，可用索引取代指標，換得 48 bits Version，且不依賴任何平台的位址寬度假設。48 bits 繞回所需修改次數可以達到 10 的 14 次方量級。
* Version 是機率性保護，非絕對保證，位元數決定繞回難度。

### 驗證

* 修復前:壓力測試 segfault
* 修復後:同一測試全綠， 單執行緒測試亦維持通過
* 後續以 ThreadSanitizer 進一步驗證同步關係完整性，詳見測試策略章節

## 測試策略

### 單執行緒功能測試

1. 測試全部借出後借出地址是否為 8 的倍數 借出的位置是否重複(利用set容器驗證) 是否成功計借出全部位址。並且全部借出後對比 set 的容器裡的值數量是否和池子的容量相同。
2. 測試全部借出後 FreeList 是否為空
3. 測試歸還後功能是否正常。全部歸還後再度全部借出
4. 透過多輪的借出和歸還，測試used(), available(), peakUsage() 的計算是否正確
5. RAII 功能測試。測試 makeUnique 的各種功能是否正常，以及丟出例外時的處理是否如預期

### 多執行緒功能測試

#### 測試方法

每條執行緒取得區塊後，寫入自身 thread_id,yield() 讓出時間片，再讀回比對。若讀到的值不是自己寫的，代表該區塊同時被配置給了另一條執行緒。
使用 volatile 指標，避免編譯器將寫入與讀回優化合併，導致檢查失效。  
用 `std::thread::hardware_concurrency()` 得到本機邏輯核心數為 12，但因為池子容量為 8 塊，因此執行緒數量採用 8 條，避免大於 8 執行緒配置不到記憶體，無法達成測試競爭的效果。使用高迴圈次數(100萬次)及小池子來最大化競爭密度。大池子因為競爭稀疏反而測不出東西  
註:此處為正確性測試的配置(刻意用小池子最大化競爭密度);效能測量使用 MemoryPool<65536, 32>(2048 塊)以避免大量配置失敗扭曲數據。

#### 壓力測試本身的設計考量

測試用的 conflictCount 採用 memory_order_relaxed。除了成本考量外，更重要的是過度同步會抑制執行緒交錯，反而降低目標 race 的觸發機率。子執行緒僅累加原子計數器，所有檢查在 join() 之後於主執行緒進行，因為輸出與計數本身並非執行緒安全。

#### 侷限

並行 bug 是機率性的，通過測試不等於沒有 bug。
本專案的壓力測試曾在全綠的情況下，被 TSan 揪出兩處 data race(見下節)。

### ThreadSanitizer 驗證

**環境**:WSL2 Ubuntu 20.04 / GCC 10
**編譯**:`g++-10 -std=c++17 -g -O1 -fsanitize=thread -pthread test_main.cpp -o test_tsan`
**執行**:`setarch $(uname -m) -R ./test_tsan`(WSL 需停用 ASLR，否則 TSan 的影子記憶體映射會失敗)

| 階段 | 壓力測試 | TSan |
| --- | --- | --- |
| 原始版本 | segfault (ABA) | — |
| tagged index 修復後 | 全綠 | 2 個 data race |
| `next_index` 改 atomic | 全綠 | 1 類 race(測試端普通寫入 vs 池子 atomic read) |
| 測試寫入位移至 offset 8 | 全綠 | **零警告** |

**關鍵發現**:壓力測試全綠時 TSan 仍報出 race。

* **問題**: 寫入 thread_id 時出現新的問題:當寫入的資料碰到 next_index (前 8 bytes)時，會跟 free list 的 speculative read 產生 race
* **解決方法**: 把測試改成寫在區塊的第 8 個 byte 之後
* **啟發**: 侵入式 free list 使「使用者資料」與「free list 中繼資料」在同一段記憶體上重疊。這是此類設計的固有特性(已記於已知限制)。

修復前報告:[docs/tsan_before_fix.log](./docs/tsan_before_fix.log)
修復後報告:[docs/tsan_after_fix.log](./docs/tsan_after_fix.log)

## 效能測量

**環境**:Windows / MinGW GCC 14 / `-O2`
**方法**:1000 批 × 每批 1000 次 `allocate` + `deallocate`，取每批平均
**對照組**:`new Block32` / `delete`(`Block32` 為 32 bytes 的 struct，與池子區塊大小一致)

### 結果

#### **單執行緒(單位 ns)**

| | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- |
| MemoryPool | 19.7 | 26.2 | 50.8 | 52.6 |
| MutexPool | 21.9 | 28.8 | 45.7 | 58.1 |
| new/delete | 26.5 | 35.1 | 86.2 | 95.6 |

#### **多執行緒(單位 M ops / sec)**

| | N=1 | N=2 | N=4 | N=8 |
| --- | --- | --- | --- | --- |
| MemoryPool | 48.7 | 12.0 | 6.1 | 5.4 |
| MutexPool | 43.9 | 19.6 | 29.5 | 15.5 |
| new/delete | 36.4 | 69.0 | 130.4 | 159.2 |

### 觀察

#### **單執行緒**

* **p50 改善約 26%**，且具高度的一致性:p50 三次執行完全一致(MemoryPool 19.7 / MutexPool 21.9 / new 26.5)，對應到固定長度的指令序列，不存在會走到不同路徑的分支。
* **尾端延遲**:`new`/`delete` 的 p99.9 為 86.2 ns，顯著高於兩個池子(45.7 / 50.8 ns)。因為通用配置器偶爾需走 bin 搜尋、區塊合併或系統呼叫。MemoryPool 的路徑長度固定，理論上無此類尖峰。
* **MemoryPool 的 max 波動較大(28.9 ~ 131.5)**，推測來源是 OS 排程干擾(批次執行中途被切換出去，整批平均被拉高)，而非配置器本身。在通用作業系統上無法排除;p50 與 p99 是相對乾淨的指標。
* **MemoryPool 僅比 MutexPool 快 10%**:無競爭時 std::mutex 走 uncontended 快速路徑，成本與一次 CAS 相當。lock-free 的複雜度在此情境下幾乎沒有回報。

#### **多執行緒**

* **MemoryPool 在 N≥2 時 throughput 崩落(48.7 → 12.0 M ops/s)**。單一共享 head 造成 cache line 在核心間持續彈跳，所有 CAS 都需取得該列的獨佔權。
* **MutexPool 較平穩**:mutex 競爭時會讓執行緒睡眠，減少對快取列的持續存取;lock-free 的持續重試反而加劇爭用。lock-free 保證的是無阻塞性(不因單一執行緒被中斷而全體停滯)，不是絕對效能。
* **new/delete 線性增長**:現代 malloc 具備 thread-local cache，小物件配置幾乎不碰共享狀態。代價是記憶體用量不可預測、需執行期向 OS 索取，這正是本專案的嵌入式情境所禁止的。

### 優化嘗試:cache line 對齊(已回退)

* **假設**:head 與兩個統計計數器共佔一條 cache line，可能因 false sharing 互相干擾。
* **實驗**:三個 atomic 成員加上 alignas(64)。
* **結果**:多執行緒吞吐量無顯著改善(N=2: 12.4 → 11.1 M ops/s)。據此判定瓶頸為 true sharing(所有執行緒爭用同一個 head)而非 false sharing。
* **決策**:回退。 alignas(64) 為每個 atomic 引入至多 56 bytes padding;對 MemoryPool<256, 32> 而言是 75% 的記憶體膨脹，與「模擬 MCU 受限 SRAM」的核心約束直接衝突。在記憶體極度受限的情境下，用 75% 的空間換取測量不出的改善是錯誤的取捨。

### **結論與適用邊界**:MemoryPool 的價值在於單執行緒下最低且最可預測的延遲、零動態配置、記憶體用量編譯期固定。不在於多執行緒吞吐量。單一共享 free list 的架構限制了擴展性。改善方向見未來工作

### 量測方法的說明

* **為何採批次平均**:Windows 上 `steady_clock` 的解析度是 100 ns，而單次 `allocate`+`deallocate` 約 19 ns ，比時脈的最小刻度還小。單次計時只會得到 0 或 100 的整數倍。改為量測整批 1000 次的總時間再平均，將解析度誤差稀釋。
* **代價**:量到的是「批次平均延遲的分布」，單次的極端尖峰會被同批的其他 999 次稀釋。
* **計時開銷**:`steady_clock::now()` 單次約 25.5 ns，比被測操作本身還慢。但批次量測中每批僅呼叫兩次 `now()`，分攤至1000次後約 0.05 ns，可忽略。
* **防止最佳化**:`-O2` 下編譯器會判定「配置後立即釋放且結果未被使用」而刪除整個迴圈。以 `volatile` 累加指標值，避免迴圈被優化掉，使其具有可觀察的效果。

### 比較的前提

本測量的前提是「固定大小、生命週期在池內循環」的配置模式。這正是 MemoryPool 的設計目標場景。`new`/`delete` 作為通用配置器，需處理任意大小、記憶體碎片、跨執行緒歸還等本專案不支援的情境，其額外成本部分來自這些功能。此比較說明的是「在特定場景下專用配置器的優勢」，而非通用效能的優劣。

## 設計取捨

1. 耗盡時回傳 nullptr，而非丟 `std::bad_alloc`:
    * 理由:嵌入式情境。例外機制需要 unwinding table 佔 ROM，且丟例外的延遲不可預測，與「O(1) 最壞延遲」的設計目標衝突。
    * 代價:使用者必須自己檢查回傳值，忘記檢查就是解引用 null 。
2. 統計介面定位為診斷用途，不保證即時準確
    * 理由:並行環境下在回傳瞬間就可能過時，想要一致的話需要鎖，違背 lock-free 目標。
    * 代價:使用者不能用它做控制流程判斷。已在上方中明確標註。
3. operator new 使用具體型別而非泛型模板
    * 理由:原本寫成 `template<typename Pool> void* operator new(size_t, Pool&)`，結果 `std::set` 內部的 `::new(__node) _Rb_tree_node<...>` 也匹配到這個多載，編譯時報出「對紅黑樹節點指標呼叫 blocksize()」的錯誤。改回 `MemoryPool<P,B>&` 恢復型別隔離。
    * 教訓:過度泛型會破壞型別隔離，operator new 這種全域多載尤其危險。
4. makeUnique 採用 placement new 的自動回收，而非手動 try/catch
    * 理由:建構子丟例外時，編譯器自動呼叫配對的 placement delete，程式碼最短。
    * 代價:GCC 的 -Wmismatched-new-delete 對此有誤報，需局部抑制。已用 Boom 測試(1000 次例外)證明回收正確。
5. 統計介面不做跨變數的 assert
    * 理由:used() <= peakUsage() 涉及兩個獨立的原子變數，兩次 load 之間狀態可能改變，強行斷言會使診斷函式誤中止程式。

## 已知限制

* allocate 的 speculative read 可能讀取剛被配置出去的區塊的前 8 bytes(next_index 所在位置)。已將 next_index 改為 std::atomic 使其在標準上良好定義，但使用者若在區塊前 8 bytes 存放資料，該資料可能被池子以 atomic load 讀取(讀到的值只會導致 CAS 重試，不影響正確性)。徹底解決需要 hazard pointer 或 epoch-based reclamation。
* 多執行緒吞吐量受限於單一共享 free list;N≥2 時因 cache line 爭用而顯著下降(見效能測量)。改善方向見未來工作。
* 區塊記憶體透過 reinterpret_cast 在 FreeNode 與使用者型別間切換，未使用 placement new 顯式建構 FreeNode。由於 std::atomic<uint64_t> 佈局與 uint64_t 相同，實務上主流編譯器均正常運作，但屬標準層面的灰色地帶。
* GCC 版本相容性(#pragma GCC diagnostic ignored "-Wmismatched-new-delete" 在 GCC < 11 會產生 -Wpragmas 警告)

## 未來工作

* per-thread free list:每條執行緒持有獨立的小型 free list，耗盡時才向全域池借用(malloc 的 tcache 思路)。可同時保有「總量編譯期固定」與「低爭用」，是解決多執行緒擴展性的正確方向。
* 多尺寸池分派(16/32/64 bytes)實作
