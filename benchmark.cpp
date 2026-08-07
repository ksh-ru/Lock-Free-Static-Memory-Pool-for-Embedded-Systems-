#include "MemoryPool.hpp"
#include <iostream>
#include <chrono>
#include <vector>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <mutex>
#include <thread>


MemoryPool<1024, 32> test_pool;
MemoryPool<65536, 32> test_pool_thread1;
MemoryPool<65536, 32> test_pool_thread2;
MemoryPool<65536, 32> test_pool_thread4;
MemoryPool<65536, 32> test_pool_thread8;

int LOOP_TIME = 1000;
int SINGLE_VALUE_LOOP_TIME = 1000;

struct Block32{       // 建立一個 32 bytes 的物件來跟 Block 大小設定為 32 bytes 的 MemoeyPool 比較
    char data[32];
};

template <size_t POOL_SIZE, size_t BLOCK_SIZE>
class MutexPool
{
public:
	// 獲取容量
	static constexpr size_t capacity(){
		return POOL_SIZE / BLOCK_SIZE;
	}
private:
    alignas(8) std::array<uint8_t, POOL_SIZE> arr;

    struct Node
    {
        Node* next;
    };

    Node* head;
    std::mutex mtx;

public:
    // 建構子
	MutexPool(){
        head = reinterpret_cast<Node*>(&arr[0]);
        Node* curr = head;
        for(size_t i = BLOCK_SIZE; i < POOL_SIZE; i += BLOCK_SIZE){
            curr->next = reinterpret_cast<Node*>(&arr[i]);
            curr = curr->next;
        }
        curr->next = nullptr;
    };

	// 借出空間
	void* allocate(){   // std::mutex::lock() 可能丟 std::system_error，所以 MutexPool 的 allocate/deallocate 不標 noexcept
        std::lock_guard<std::mutex> lock(mtx);
        Node* node = head;

        if(head != nullptr){
            head = head->next;
        }
        
        return node;
    }

	// 歸還空間
	void deallocate(void *ptr){   // std::mutex::lock() 可能丟 std::system_error，所以 MutexPool 的 allocate/deallocate 不標 noexcept
        std::lock_guard<std::mutex> lock(mtx);
        if(ptr != nullptr){
            Node* node = reinterpret_cast<Node*>(ptr);
            node->next = head;
            head = node;
        }
    };

	static constexpr size_t blocksize(){
		return BLOCK_SIZE;
	}

    // 禁制複製與搬移
	MutexPool(const MutexPool&) = delete;              // 拷貝建構子
	MutexPool& operator=(const MutexPool&) = delete;   // 拷貝賦值
	MutexPool(MutexPool&&) = delete;                   // 搬移建構子
	MutexPool& operator=(MutexPool&&) = delete;        // 搬移賦值
};

MutexPool<1024, 32> test_mutex;
MutexPool<65536, 32> test_mutex_thread1;
MutexPool<65536, 32> test_mutex_thread2;
MutexPool<65536, 32> test_mutex_thread4;
MutexPool<65536, 32> test_mutex_thread8;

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
    volatile uintptr_t sink = 0;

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
    volatile uintptr_t sink = 0;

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

// Pool 的多執行緒任務
template <typename Pool>
void thread_task(Pool& pool, int OPT_TIME){
    volatile uintptr_t sink = 0;
    for(int i = 0; i < OPT_TIME; i++){
        void* raw = pool.allocate();
        if(raw == nullptr){
            continue;
        }
        sink += reinterpret_cast<uintptr_t>(raw);
        pool.deallocate(raw);
    }
}

// new 的多執行緒任務
void thread_task_new(int OPT_TIME){
    volatile uintptr_t sink = 0;

    for(int i = 0; i < OPT_TIME; i++){
        Block32* ptr = new Block32;
        sink += reinterpret_cast<uintptr_t>(ptr);
        delete ptr;
    }
}

// 測試 Pool 每秒操作數
template <typename Pool>
double thread_test_pool(Pool& pool, int num_threads){
    int OPT_TIME = 1000000;
    auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> t_pool;

    t_pool.reserve(num_threads);
    for(int i = 0; i < num_threads; i++){
        t_pool.emplace_back(thread_task<Pool>, std::ref(pool), OPT_TIME);
    }

    for(auto& t : t_pool){
        if(t.joinable()){
            t.join();
        }
    }

    auto end = std::chrono::steady_clock::now();
    auto duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    return static_cast<double>(OPT_TIME * num_threads * 1e9) /  static_cast<double>(duration_ns.count());
}

// 測試 new 的每秒操作數
double thread_test_new(int num_threads){
    int OPT_TIME = 1000000;
    auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> t_new;

    t_new.reserve(num_threads);
    for(int i = 0; i < num_threads; i++){
        t_new.emplace_back(thread_task_new, OPT_TIME);
    }

    for(auto& t : t_new){
        if(t.joinable()){
            t.join();
        }
    }

    auto end = std::chrono::steady_clock::now();
    auto duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
    return static_cast<double>(OPT_TIME * num_threads * 1e9) /  static_cast<double>(duration_ns.count());
}

int main()
{
    std::vector<double> pool_exe_time;
    std::vector<double> mutex_exe_time;
    std::vector<double> new_exe_time;
    std::vector<double> clock_record;
    volatile uintptr_t sink = 0;
    double clock_exe_duration;
    double pool_median;
    double pool_p99;
    double pool_p999;
    double pool_max;
    double mutex_median;
    double mutex_p99;
    double mutex_p999;
    double mutex_max;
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

    // 測試 MutexPool 的 execute time
    test_time(test_mutex, mutex_exe_time);

    std::sort(mutex_exe_time.begin(), mutex_exe_time.end());

    mutex_median = get_median(mutex_exe_time);       // 取得中位數
    mutex_p99 = percentile(mutex_exe_time, 0.99);     // 取得 pr99
    mutex_p999 = percentile(mutex_exe_time, 0.999);   // 取得 pr99.9
    auto mutex_max_it = std::max_element(mutex_exe_time.begin(), mutex_exe_time.end());
    mutex_max = *mutex_max_it;

    // 測試 new/delete 的 execute time
    test_time_new(new_exe_time);

    std::sort(new_exe_time.begin(), new_exe_time.end());

    new_median = get_median(new_exe_time);       // 取得中位數
    new_p99 = percentile(new_exe_time, 0.99);     // 取得 pr99
    new_p999 = percentile(new_exe_time, 0.999);   // 取得 pr99.9
    auto new_max_it = std::max_element(new_exe_time.begin(), new_exe_time.end());
    new_max = *new_max_it;

    // 測試 MemoryPool, MutexPool, new 的每秒操作數
    // 執行緒 N = 1
    int N = 1;
    double pool_thread_time_1 = thread_test_pool(test_pool_thread1, int(N));
    double mutex_thread_time_1 = thread_test_pool(test_mutex_thread1, int(N));
    double new_thread_time_1 = thread_test_new(int(N));

    // 執行緒 N = 2
    N = 2;
    double pool_thread_time_2 = thread_test_pool(test_pool_thread2, int(N));
    double mutex_thread_time_2 = thread_test_pool(test_mutex_thread2, int(N));
    double new_thread_time_2 = thread_test_new(int(N));

    // 執行緒 N = 4
    N = 4;
    double pool_thread_time_4 = thread_test_pool(test_pool_thread4, int(N));
    double mutex_thread_time_4 = thread_test_pool(test_mutex_thread4, int(N));
    double new_thread_time_4 = thread_test_new(int(N));

    // 執行緒 N = 8
    N = 8;
    double pool_thread_time_8 = thread_test_pool(test_pool_thread8, int(N));
    double mutex_thread_time_8 = thread_test_pool(test_mutex_thread8, int(N));
    double new_thread_time_8 = thread_test_new(int(N));
    

    // Print out
    std::cout << "Single-thread" << '\n';
    std::cout << "clock overhead: " << clock_exe_duration << " ns" << '\n';

    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(13) << "|" << std::setw(10) << "|    p50     |    p99     |   p99.9    |    max     |\n";
    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| MemoryPool |" << std::setw(7) << pool_median << " ns | " << std::setw(7) << pool_p99 << " ns | " << std::setw(7) << pool_p999 << " ns | " << std::setw(7) << pool_max << " ns | " << '\n';
    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| MutexPool |" << std::setw(7) << mutex_median << " ns | " << std::setw(7) << mutex_p99 << " ns | " << std::setw(7) << mutex_p999 << " ns | " << std::setw(7) << mutex_max << " ns | " << '\n';
    std::cout << "------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| new/delete |" << std::setw(7) << new_median << " ns | " << std::setw(7) << new_p99 << " ns | " << std::setw(7) << new_p999 << " ns | " << std::setw(7) <<  new_max << " ns |" << '\n';
    std::cout << "------------------------------------------------------------------\n";

    std::cout << '\n';
    std::cout << "Multi-threads" << '\n';

    std::cout << "--------------------------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(13) << "| Exe-time per ops       |" << std::setw(10) << "     N = 1    |     N = 2    |    N = 4     |     N = 8    |\n";
    std::cout << "--------------------------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| MemoryPool ( M / ops ) | " << std::setw(12) << pool_thread_time_1 / 1e6 << " | " << std::setw(12) << pool_thread_time_2 / 1e6 << " | " << std::setw(12) << pool_thread_time_4 / 1e6 << " | " << std::setw(12) << pool_thread_time_8 / 1e6 << " | " << '\n';
    std::cout << "--------------------------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| MutexPool ( M / ops )  | " << std::setw(12) << mutex_thread_time_1 / 1e6 << " | " << std::setw(12) << mutex_thread_time_2 / 1e6 << " | " << std::setw(12) << mutex_thread_time_4 / 1e6 << " | " << std::setw(12) << mutex_thread_time_8 / 1e6 << " | " << '\n';
    std::cout << "--------------------------------------------------------------------------------------\n";
    std::cout << std::left << std::setw(15) << "| new/delete ( M / ops ) | " << std::setw(12) << new_thread_time_1 / 1e6 << " | " << std::setw(12) << new_thread_time_2 / 1e6 << " | " << std::setw(12) << new_thread_time_4 / 1e6 << " | " << std::setw(12) <<  new_thread_time_8 / 1e6 << " |" << '\n';
    std::cout << "--------------------------------------------------------------------------------------\n";

    return 0;
}