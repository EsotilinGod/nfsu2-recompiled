#pragma once

#include <algorithm>
#include <atomic>
#include <queue>
#include <vector>

#ifdef __ANDROID__
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "../util/thread.h"
#include "../util/util_env.h"

namespace dxvk {

  inline void setBackgroundCompilerThreadPriority() {
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10);
    // Reset affinity inherited from the guest render thread so background
    // compilation can run on efficiency cores instead of starving big cores.
    long count = sysconf(_SC_NPROCESSORS_CONF);
    if (count > 0) {
      cpu_set_t all;
      CPU_ZERO(&all);
      long limit = std::min<long>(count, CPU_SETSIZE);
      for (long cpu = 0; cpu < limit; ++cpu)
        CPU_SET(cpu, &all);
      sched_setaffinity(0, sizeof(all), &all);
    }
#endif
  }

  /**
   * \brief Background graphics pipeline compiler
   *
   * Compiles newly encountered graphics pipelines off the command-submission
   * thread when DXVK_ASYNC != "0" so entering new areas does not stall.
   */
  class DxvkAsyncCompiler {

  public:

    explicit DxvkAsyncCompiler(uint32_t numWorkers) {
      for (uint32_t i = 0; i < numWorkers; ++i)
        m_workers.emplace_back([this] () { workerFunc(); });
    }

    ~DxvkAsyncCompiler() {
      stop();
    }

    DxvkAsyncCompiler(const DxvkAsyncCompiler&) = delete;
    DxvkAsyncCompiler& operator = (const DxvkAsyncCompiler&) = delete;

    void queue(
            DxvkGraphicsPipeline*          pipeline,
      const DxvkGraphicsPipelineStateInfo& state,
      const DxvkRenderPass*                renderPass) {
      std::lock_guard<dxvk::mutex> lock(m_mutex);
      if (m_stop.load(std::memory_order_relaxed))
        return;
      m_pending.fetch_add(1, std::memory_order_relaxed);
      m_queue.push({ pipeline, state, renderPass });
      m_cond.notify_one();
    }

    bool isCompiling() const {
      return m_pending.load(std::memory_order_acquire) > 0
          || m_busy.load(std::memory_order_acquire) > 0;
    }

    void stop() {
      {
        std::lock_guard<dxvk::mutex> lock(m_mutex);
        if (m_stop.exchange(true, std::memory_order_acq_rel))
          return;
        std::queue<Entry> empty;
        m_queue.swap(empty);
        m_pending.store(0, std::memory_order_release);
        m_cond.notify_all();
      }
      for (auto& worker : m_workers) {
        if (worker.joinable())
          worker.join();
      }
      m_workers.clear();
    }

  private:

    struct Entry {
      DxvkGraphicsPipeline*         pipeline;
      DxvkGraphicsPipelineStateInfo state;
      const DxvkRenderPass*         renderPass;
    };

    dxvk::mutex               m_mutex;
    dxvk::condition_variable  m_cond;
    std::queue<Entry>         m_queue;
    std::atomic<bool>         m_stop    = { false };
    std::atomic<uint32_t>     m_busy    = { 0 };
    std::atomic<uint32_t>     m_pending = { 0 };
    std::vector<dxvk::thread> m_workers;

    void workerFunc() {
      env::setThreadName("dxvk-async");
      setBackgroundCompilerThreadPriority();

      while (true) {
        Entry item;
        {
          std::unique_lock<dxvk::mutex> lock(m_mutex);
          m_cond.wait(lock, [this] () {
            return m_stop.load(std::memory_order_relaxed) || !m_queue.empty();
          });
          if (m_stop.load(std::memory_order_relaxed))
            break;
          item = m_queue.front();
          m_queue.pop();
          m_busy.fetch_add(1, std::memory_order_relaxed);
        }

        item.pipeline->compilePipelineAsync(item.state, item.renderPass);

        m_busy.fetch_sub(1, std::memory_order_release);
        if (!m_stop.load(std::memory_order_relaxed)) {
          uint32_t expected = m_pending.load(std::memory_order_relaxed);
          while (expected > 0 && !m_pending.compare_exchange_weak(
              expected, expected - 1, std::memory_order_release, std::memory_order_relaxed)) { }
        }
      }
    }

  };

}
