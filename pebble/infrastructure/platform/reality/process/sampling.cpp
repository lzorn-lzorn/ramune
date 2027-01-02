// sampling.cpp —— 利用率双采样换算(平台无关, 零平台分支).
//
// 结构: 平台目录下的 sampling.cpp 只读"原生计数器"(native.hpp);
// 本文件负责把两次计数器的增量换算成百分比/速率, 并提供无状态自由函数
// 与有状态 sampler 两种形态. 首次采样 CpuPercent/速率均为 0.

#include <infrastructure/platform/reality/process/sampling.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <utility>

#include <infrastructure/platform/reality/process/native.hpp>

namespace pebble::infra::platform {

namespace {

/**
 * @brief 增量百分比(0..100); 分母为 0 或增量为负(计数器回落)时返回 0.
 */
f64 safePercent(u64 Delta, u64 Total) noexcept {
    if (Total == 0 || Delta > Total) {
        return 0.0;
    }
    return 100.0 * static_cast<f64>(Delta) / static_cast<f64>(Total);
}

/**
 * @brief 两次快照间的墙钟秒数; 非法(时间回退/同时刻)返回 0.
 */
f64 elapsedSeconds(clock_type::time_point const& Prev, clock_type::time_point const& Cur) noexcept {
    if (Cur <= Prev) {
        return 0.0;
    }
    return std::chrono::duration_cast<std::chrono::duration<f64>>(Cur - Prev).count();
}

} // namespace

std::expected<process_utilization, platform_error>
queryProcessUtilization(process_id Pid, process_utilization const* Prev) {
    auto Counters = impl::readProcessCounters(Pid);
    if (!Counters) {
        return std::unexpected(std::move(Counters.error()));
    }

    process_utilization Result;
    Result.Pid = Pid;
    Result.CpuTimeNs = Counters->CpuTimeNs;
    Result.ResidentBytes = Counters->ResidentBytes;
    Result.VirtualBytes = Counters->VirtualBytes;
    Result.SocketCount = Counters->SocketCount;
    Result.NetBytesSent = Counters->NetBytesSent;
    Result.NetBytesReceived = Counters->NetBytesReceived;
    Result.SampleTime = clock_type::now();

    // CPU% 双采样: ΔCPU时间 / Δ墙钟时间(计数器回落 = 进程重启, 计零)
    if (Prev != nullptr && Prev->Pid == Pid && Counters->CpuTimeNs >= Prev->CpuTimeNs) {
        f64 const Elapsed = elapsedSeconds(Prev->SampleTime, Result.SampleTime);
        if (Elapsed > 0.0) {
            Result.CpuPercent = static_cast<f64>(Counters->CpuTimeNs - Prev->CpuTimeNs)
                              / 1'000'000'000.0 / Elapsed * 100.0;
        }
    }
    return Result;
}

std::expected<system_utilization, platform_error>
querySystemUtilization(system_utilization const* Prev) {
    auto Counters = impl::readSystemCounters();
    if (!Counters) {
        return std::unexpected(std::move(Counters.error()));
    }

    system_utilization Result;
    Result.CpuBusyTicks = Counters->CpuBusyTicks;
    Result.CpuTotalTicks = Counters->CpuTotalTicks;
    Result.TotalMemoryBytes = Counters->TotalMemoryBytes;
    Result.AvailableMemoryBytes = Counters->AvailableMemoryBytes;
    Result.NetBytesReceived = Counters->NetBytesReceived;
    Result.NetBytesSent = Counters->NetBytesSent;
    Result.SampleTime = clock_type::now();

    // 内存占用率与历史无关, 每次都可计算
    if (Counters->TotalMemoryBytes > 0) {
        Result.MemoryPercent = safePercent(
            Counters->TotalMemoryBytes - std::min<usize>(
                Counters->AvailableMemoryBytes, Counters->TotalMemoryBytes),
            Counters->TotalMemoryBytes);
    }

    // CPU% 与网络速率为双采样导数
    if (Prev != nullptr && Prev->CpuTotalTicks > 0
        && Counters->CpuTotalTicks >= Prev->CpuTotalTicks) {
        Result.CpuPercent = safePercent(Counters->CpuBusyTicks - Prev->CpuBusyTicks,
                                        Counters->CpuTotalTicks - Prev->CpuTotalTicks);
        f64 const Elapsed = elapsedSeconds(Prev->SampleTime, Result.SampleTime);
        if (Elapsed > 0.0) {
            if (Counters->NetBytesReceived >= Prev->NetBytesReceived) {
                Result.NetReceiveRateBps = static_cast<f64>(
                    Counters->NetBytesReceived - Prev->NetBytesReceived) / Elapsed;
            }
            if (Counters->NetBytesSent >= Prev->NetBytesSent) {
                Result.NetSendRateBps = static_cast<f64>(
                    Counters->NetBytesSent - Prev->NetBytesSent) / Elapsed;
            }
        }
    }
    return Result;
}

// ---- sampler 状态 -----------------------------------------------------------

struct process_sampler::sampler_state {
    std::optional<process_utilization> LastSample;
};

process_sampler::process_sampler() noexcept = default;
process_sampler::~process_sampler() = default;
process_sampler::process_sampler(process_sampler&& Other) noexcept = default;
process_sampler& process_sampler::operator=(process_sampler&& Other) noexcept = default;

std::expected<process_utilization, platform_error> process_sampler::sample(process_id Pid) {
    if (!State) {
        State = std::make_unique<sampler_state>();
    }
    auto Result = queryProcessUtilization(Pid, State->LastSample ? &*State->LastSample : nullptr);
    if (Result) {
        State->LastSample = *Result;
    }
    return Result;
}

void process_sampler::reset() noexcept {
    if (State) {
        State->LastSample.reset();
    }
}

struct system_sampler::sampler_state {
    std::optional<system_utilization> LastSample;
};

system_sampler::system_sampler() noexcept = default;
system_sampler::~system_sampler() = default;
system_sampler::system_sampler(system_sampler&& Other) noexcept = default;
system_sampler& system_sampler::operator=(system_sampler&& Other) noexcept = default;

std::expected<system_utilization, platform_error> system_sampler::sample() {
    if (!State) {
        State = std::make_unique<sampler_state>();
    }
    auto Result = querySystemUtilization(State->LastSample ? &*State->LastSample : nullptr);
    if (Result) {
        State->LastSample = *Result;
    }
    return Result;
}

void system_sampler::reset() noexcept {
    if (State) {
        State->LastSample.reset();
    }
}

} // namespace pebble::infra::platform
