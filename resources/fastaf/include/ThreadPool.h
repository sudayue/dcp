#ifndef THREAD_POOL_H
#define THREAD_POOL_H

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

/** 常驻求解线程池；future 就绪前释放 callable 捕获，请求只需等待自身 future。 */
class ThreadPool
{
public:
    using WorkerLauncher = std::function<std::thread(std::function<void()>)>;

    explicit ThreadPool(std::size_t threads, WorkerLauncher launcher = {})
    {
        if (threads == 0) {
            throw std::invalid_argument("求解线程数必须为正数");
        }
        m_workers.reserve(threads);
        if (!launcher) {
            launcher = [](std::function<void()> work) { return std::thread(std::move(work)); };
        }
        try {
            for (std::size_t index = 0; index < threads; ++index) {
                m_workers.push_back(launcher([this] { RunWorker(); }));
            }
        } catch (...) {
            Close();
            JoinWorkers();
            throw;
        }
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    ~ThreadPool()
    {
        Close();
        JoinWorkers();
    }

    std::size_t Size() const { return m_workers.size(); }

    /** 停止准入；已接收任务继续排空。调用者负责通知任务取消。 */
    void Close()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_closed = true;
        }
        m_condition.notify_all();
    }

    /** 截止只限制等待，超时后对象和借用资源仍须保留。 */
    bool DrainUntil(std::chrono::steady_clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_until(lock, deadline, [this] { return m_tasks.empty() && m_active == 0; });
    }

    bool CloseAndDrainUntil(std::chrono::steady_clock::time_point deadline)
    {
        Close();
        if (!DrainUntil(deadline)) {
            return false;
        }
        JoinWorkers();
        return true;
    }

    template <class F, class... Args>
    auto enqueue(F&& function, Args&&... arguments) -> std::future<std::invoke_result_t<F, Args...>>
    {
        using TResult = std::invoke_result_t<F, Args...>;
        auto bound = std::bind(std::forward<F>(function), std::forward<Args>(arguments)...);
        using TCallable = decltype(bound);
        auto work = std::make_shared<std::optional<TCallable>>(std::move(bound));
        auto completion = std::make_shared<std::promise<TResult>>();
        auto result = completion->get_future();
        std::function<void()> task = [work, completion] {
            try {
                if constexpr (std::is_void_v<TResult>) {
                    (**work)();
                    // promise shared state 不保留 callable；捕获析构先于结果就绪。
                    work->reset();
                    completion->set_value();
                } else {
                    auto value = (**work)();
                    work->reset();
                    completion->set_value(std::move(value));
                }
            } catch (...) {
                auto error = std::current_exception();
                work->reset();
                completion->set_exception(error);
            }
        };
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_closed) {
            throw std::runtime_error("求解线程池已经关闭");
        }
        m_tasks.push(std::move(task));
        m_condition.notify_one();
        return result;
    }

private:
    void RunWorker()
    {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_condition.wait(lock, [this] { return m_closed || !m_tasks.empty(); });
                if (m_closed && m_tasks.empty()) {
                    return;
                }
                task = std::move(m_tasks.front());
                m_tasks.pop();
                ++m_active;
            }
            task();
            task = {};
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                --m_active;
            }
            m_condition.notify_all();
        }
    }

    void JoinWorkers()
    {
        for (auto& worker : m_workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    std::vector<std::thread> m_workers;
    std::queue<std::function<void()>> m_tasks;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::size_t m_active = 0;
    bool m_closed = false;
};

#endif
