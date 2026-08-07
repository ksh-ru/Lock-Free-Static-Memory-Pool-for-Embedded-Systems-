#include "MemoryPool.hpp"
#include <iostream>
#include <chrono>
#include <vector>
#include <algorithm>
#include <cmath>
#include <iomanip>


MemoryPool<1024, 32> test_pool;

int LOOP_TIME = 1000;
int SINGLE_VALUE_LOOP_TIME = 1000;

struct Block32{       // 建立一個 32 bytes 的物件來跟 Block 大小設定為 32 bytes 的 MemoeyPool 比較
    char data[32];
};

double get_median(std::vector<double> &t){ // 取得中位數
    if (t.empty())
    {
        return 0;
    }

    size_t n = t.size();
    size_t mid = n / 2;

    if (n % 2 == 0)
    {
        return (t[mid] + t[mid - 1]) / 2.0;
    }
    else
    {
        return t[mid];
    }
}

double percentile(std::vector<double> &t, double p)
{ // 取得 pr99
    if (t.empty())
    {
        return 0;
    }

    size_t n = t.size();
    size_t p99_index = static_cast<size_t>(std::ceil(p * n)) - 1;
    if (p99_index >= n)
    {
        p99_index = n - 1; // 防呆
    }

    return t[p99_index];
}

template <typename Pool>
void test_time(Pool &pool, std::vector<double>& exe_time)
{
    volatile uint64_t sink = 0;

    // 空跑一次防止 cache miss
    for (int i = 0; i < 100; i++)
    {
        void* p = pool.allocate();
        sink += reinterpret_cast<uintptr_t>(p);
        pool.deallocate(p);
    }

    for (int j = 0; j < LOOP_TIME; j++){
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < SINGLE_VALUE_LOOP_TIME; i++)
        {
            void* p = pool.allocate();
            sink += reinterpret_cast<uintptr_t>(p); // 讓 p 有可觀察的用途，防止編譯器把整個迴圈優化掉
            pool.deallocate(p);
        }
        auto end = std::chrono::steady_clock::now();

        auto duration_ms = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);

        double avg = static_cast<double>(duration_ms.count()) / SINGLE_VALUE_LOOP_TIME;
        exe_time.push_back(avg);
    }
}

void test_time_new(std::vector<double>& exe_time)
{
    volatile uint64_t sink = 0;

    // 空跑一次防止 cache miss
    for (int i = 0; i < 100; i++)
    {
        Block32* p = new Block32;
        sink += reinterpret_cast<uintptr_t>(p);
        delete p;
    }

    for (int j = 0; j < LOOP_TIME; j++){
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < SINGLE_VALUE_LOOP_TIME; i++)
        {
            Block32* p = new Block32;
            sink += reinterpret_cast<uintptr_t>(p); // 讓 p 有可觀察的用途，防止編譯器把整個迴圈優化掉
            delete p;
        }
        auto end = std::chrono::steady_clock::now();

        auto duration_ms = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);

        double avg = static_cast<double>(duration_ms.count()) / SINGLE_VALUE_LOOP_TIME;
        exe_time.push_back(avg);
    }
}

int main()
{
    std::vector<double> pool_exe_time;
    std::vector<double> new_exe_time;
    std::vector<double> clock_record;
    volatile uint64_t sink = 0;
    double clock_exe_duration;
    double pool_median;
    double pool_p99;
    double pool_p999;
    double pool_max;
    double new_median;
    double new_p99;
    double new_p999;
    double new_max;

    // 計算呼叫單次 std::chrono::steady_clock::now() 所需時間
    for (int j = 0; j < 1000; j++){
        auto clock_start = std::chrono::steady_clock::now();
        for (int i = 0; i < 1000; i++)        // 呼叫 1000 次
        {
            sink += std::chrono::steady_clock::now().time_since_epoch().count();
        }
        auto clock_end = std::chrono::steady_clock::now();

        auto clock_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(clock_end - clock_start);

        double avg = static_cast<double>(clock_ns.count()) / 1000;     // 取平均
        clock_record.push_back(avg);
    }
    clock_exe_duration = get_median(clock_record);

    // 測試 MemoryPool 的 execute time
    test_time(test_pool, pool_exe_time);

    std::sort(pool_exe_time.begin(), pool_exe_time.end());

    pool_median = get_median(pool_exe_time);       // 取得中位數
    pool_p99 = percentile(pool_exe_time, 0.99);     // 取得 pr99
    pool_p999 = percentile(pool_exe_time, 0.999);   // 取得 pr99.9
    auto pool_max_it = std::max_element(pool_exe_time.begin(), pool_exe_time.end());
    pool_max = *pool_max_it;

    // 測試 new/delete 的 execute time
    test_time_new(new_exe_time);

    std::sort(new_exe_time.begin(), new_exe_time.end());

    new_median = get_median(new_exe_time);       // 取得中位數
    new_p99 = percentile(new_exe_time, 0.99);     // 取得 pr99
    new_p999 = percentile(new_exe_time, 0.999);   // 取得 pr99.9
    auto new_max_it = std::max_element(new_exe_time.begin(), new_exe_time.end());
    new_max = *new_max_it;

    // Print out
    std::cout << "clock overhead: " << clock_exe_duration << " ns" << '\n';

    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(13) << "|" << std::setw(10) << "|    p50     |    p99     |   p99.9    |    max     |\n";
    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| MemoryPool |" << std::setw(7) << pool_median << " ns | " << std::setw(7) << pool_p99 << " ns | " << std::setw(7) << pool_p999 << " ns | " << std::setw(7) << pool_max << " ns | " << '\n';
    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| new/delete |" << std::setw(7) << new_median << " ns | " << std::setw(7) << new_p99 << " ns | " << std::setw(7) << new_p999 << " ns | " << std::setw(7) <<  new_max << " ns |" << '\n';
    std::cout << "------------------------------------------------------------------\n";

    return 0;
}