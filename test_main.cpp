#include "MemoryPool.hpp"
#include <iostream>
#include <set>
#include <vector>
#include <thread>
#include <atomic>

MemoryPool<1024, 32> test_pool_1;
MemoryPool<1024, 32> test_pool_2;
MemoryPool<1024, 32> test_pool_3;
MemoryPool<256, 32> test_pool_4;
std::atomic<int> conflictCount{0};
int failCount = 0;
int passCount = 0;

void check(bool cond, const char* msg){
    if(cond){
        std::cout << "✅ [PASS]" << '\t' << msg << '\n';
        passCount++;
    }else{
        std::cout << "❌ [FAIL]" << '\t' << msg << '\n';
        failCount++;
    }
}



template<typename Pool>
void lend_all(std::set<void*>& ptr, Pool& pool){      // 測試全部借出後借出地址是否為 8 的倍數 借出的位置是否重複(利用set容器驗證) 是否成功計借出全部位址
    while(void* p = pool.allocate()){
        check(reinterpret_cast<std::uintptr_t>(p) % 8 == 0, "alignment");
        check(ptr.insert(p).second, "no duplicate");  // set 容器回傳值為 pair，第二項為 Boolin，判斷插入是否成功，因為 set 容器不能插入重複值，所以在位址都不一樣的情況下不應該回傳 false
    }
    check(ptr.size() == pool.capacity(), "pool fully allocated");
}

template<typename Pool>
void turn_back(std::set<void*>& ptr, Pool& pool){   // 歸還所有借出
    for(void* p : ptr){
        pool.deallocate(p);
    }
    ptr.clear();
}

struct Point{
    int x;
    int y;
    Point() : x(0), y(0){};
    Point(int a, int b) : x(a), y(b){};
};

struct Boom{
    Boom(){throw std::runtime_error("fail");}
};

template<typename Pool>
void threadTask1(unsigned int thread_id, Pool& pool){
    for(int i = 0; i < 1000; i++){
        void* raw = pool.allocate();
        if(raw == nullptr){
            continue;
        }

        auto* ptr = static_cast<volatile unsigned int*>(static_cast<void*>(static_cast<char*>(raw) + 8));    // 將 raw 轉型成 char* (已知大小的指標) 才能做位元組運算
                                                                                                             // 加上 volatile 防止編譯器省略
        *ptr = thread_id;

        std::this_thread::yield();

        if(*ptr != thread_id){
            conflictCount.fetch_add(1, std::memory_order_relaxed);
        }
        pool.deallocate(raw);
    }
}


template<typename Pool>
void test01(std::set<void*>& ptr, Pool& pool){
    lend_all(ptr, pool);
}

template<typename Pool>
void test02(Pool& pool){                          // 測試全部借出後 FreeList 是否為空
    check(pool.allocate() == nullptr, "pool should be exhausted");
}

template<typename Pool>
void test03(std::set<void*>& ptr, Pool& pool){
    lend_all(ptr, pool);
}

template<typename Pool>
void test04(std::set<void*>& ptr, Pool& pool){                          // 測試 used(), available(), peakUsage() 的計算是否正確
    check(pool.used() == 0, "test04 initial: used");
    check(pool.available() == pool.capacity(), "test04 initial: available");
    check(pool.peakUsage() == 0, "test04 initial: peak");
    for(int i = 0; i < 10; i++){       // 借 10 塊 
        void* p = pool.allocate();
        ptr.insert(p);
    }

    check(pool.used() == 10, "test04 1st Round: used");
    check(pool.available() == pool.capacity() - 10, "test04 1st Round: available");
    check(pool.peakUsage() == 10, "test04 1st Round: peak");

    for(int i = 0; i < 5; i++){      // 還 5 塊 
        std::set<void*>::iterator it = --ptr.end();
        pool.deallocate(*it);
        ptr.erase(it);
    }

    check(pool.used() == 5, "test04 2nd Round: used");
    check(pool.available() == pool.capacity() - 5, "test04 2nd Round: available");
    check(pool.peakUsage() == 10, "test04 2nd Round: peak");

    for(int i = 0; i < 3; i++){       // 借 3 塊 
        void* p = pool.allocate();
        ptr.insert(p);
    }

    check(pool.used() == 8, "test04 3rd Round: used");
    check(pool.available() == pool.capacity() - 8, "test04 3rd Round: available");
    check(pool.peakUsage() == 10, "test04 3rd Round: peak");

    for(int i = 0; i < 5; i++){       // 借 5 塊 
        void* p = pool.allocate();
        ptr.insert(p);
    }

    check(pool.used() == 13, "test04 4th Round: used");
    check(pool.available() == pool.capacity() - 13, "test04 4th Round: available");
    check(pool.peakUsage() == 13, "test04 4th Round: peak");

    turn_back(ptr, pool);

    check(pool.used() == 0, "test04 Return: used");
    check(pool.available() == pool.capacity(), "test04 Return: available");
    check(pool.peakUsage() == 13, "test04 Return: peak");
}

template<typename Pool>
void test05(Pool& pool){            // RAII 功能測試

    check(pool.used() == 0, "RAII: Before"); // makeUnique 功能檢測: 進入區間前先確認記憶體池是否為空
    {
    auto p = makeUnique<Point>(pool, 1, 2); // makeUnique 功能檢測
    check(p->x == 1 && p->y == 2, "makeUnique: value"); // makeUnique 功能檢測: 值檢測，是否正確傳入值進入型別的建構子中 (T(std::forward(args)...))
    check(pool.used() == 1, "RAII: During"); // makeUnique 功能檢測: 在區間中是否能使用
    }

    check(pool.used() == 0, "RAII: After"); // makeUnique 功能檢測: RAII檢測，離開區間是否會自動釋放記憶體池空間

    std::vector<PoolPtr<Point, PoolDeleter<Point, Pool>>> ptr;
    while(auto p = makeUnique<Point>(pool)){
        ptr.push_back(std::move(p));
    }

    check(!makeUnique<Point>(pool), "makeUnique: null when full");  // makeUnique 功能檢測: 測試池子滿時是否回傳空指標

    ptr.clear();  // 使用 RAII 功能來釋放空間

    for(int i = 0; i < 1000; i++){
        try{makeUnique<Boom>(pool);}
        catch(const std::exception&){
            // 預期 Boom 一定丟例外,接住即可;重點是驗證迴圈後 used()==0
        }
    }
    check(pool.used() == 0, "exception safety"); // makeUnique 功能檢測: 1000次例外安全檢測
}

template<typename Pool>
void test06(Pool& pool){         // 多執行緒測試
    unsigned int num_threads = std::thread::hardware_concurrency();
    if(num_threads > 8){
        num_threads = 8;
    }else if(num_threads == 0){
        num_threads = 4;
    }

    std::vector<std::thread> t;
    t.reserve(num_threads);
    for(unsigned int i = 0; i < num_threads; i++){
        t.emplace_back(threadTask1<Pool>, i, std::ref(pool));
    }

    for(auto& i : t){
        if (i.joinable()) {
            i.join(); // 主執行緒會在這裡等待該 worker 結束
        }
    }

    check(pool.used() == 0, "Multi-threads: used()");
    check(pool.peakUsage() <= pool.capacity(), "Multi-threads: peakUsage()");
    check(conflictCount.load() == 0,  "no block handed to two threads");
}

int main(){
    std::set<void*> ptr1; // 用 set 接收，因為 set 具有不重複的性質
    std::set<void*> ptr2;
    
    test01(ptr1, test_pool_1);  // 測試全部借出後借出地址是否為 8 的倍數 借出的位置是否重複(利用set容器驗證) 是否成功計借出全部位址

    test02(test_pool_1);        // 測試全部借出後 FreeList 是否為空
    turn_back(ptr1, test_pool_1);
    
    test03(ptr2, test_pool_1);  // 測試歸還是否成功
    turn_back(ptr2, test_pool_1);

    test04(ptr1, test_pool_2);  // 測試 used(), available(), peakUsage() 的計算是否正確

    test05(test_pool_3);  // RAII 功能測試

    test06(test_pool_4);
    std::cout << "[PASS] " << passCount << '/' << passCount + failCount << '\n' 
              << "[FAIL] " << failCount << '/' << passCount + failCount << '\n';
    
    return failCount == 0 ? 0 : 1;
}