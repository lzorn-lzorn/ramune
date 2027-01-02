// ipc.cpp —— 双向通道 / 帧协议 / 共享内存 / 事件 / 互斥 / SPSC 环测试.

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <future>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <foundation/concurrent/spsc_ring.hpp>
#include <infrastructure/platform/reality/ipc/frame.hpp>
#include <infrastructure/platform/reality/ipc/ipc.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/ipc/ring.hpp>
#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>
#include <infrastructure/platform/utilities/uid.hpp>
#include <tests/infrastructure/child_main.hpp>

namespace platform = pebble::infra::platform;
namespace foundation = pebble::foundation;
using platform::duplex_channel;
using platform::wakeup;
using platform::interprocess_mutex;
using platform::process;
using platform::shared_file_mapping;
using foundation::spsc_ring;

namespace {

std::string makeUniqueName(std::string_view Prefix) {
    return std::string(Prefix) + "-"
         + pebble::infra::uid::makeGUIdWithoutBackend().toString();
}

std::filesystem::path makeTempMappingPath() {
    return std::filesystem::temp_directory_path()
         / ("pebble-test-shm-" + makeUniqueName("mapping") + ".dat");
}

} // namespace

TEST_CASE("ipc: duplex_channel 匿名对收发") {
    auto Pair = duplex_channel::makeAnonymousPair();
    REQUIRE(Pair);
    auto& [A, B] = *Pair;

    std::string_view const Message = "hello-channel";
    auto Sent = A.write(std::span<std::byte const>(
        reinterpret_cast<std::byte const*>(Message.data()), Message.size()));
    REQUIRE(Sent);
    REQUIRE(Sent->Transferred == Message.size());

    std::array<std::byte, 64> Buffer{};
    auto Received = B.read(Buffer);
    REQUIRE(Received);
    REQUIRE(std::string_view(reinterpret_cast<char const*>(Buffer.data()),
                             Received->Transferred) == Message);
}

TEST_CASE("ipc: frame 收发与 CRC") {
    auto Pair = duplex_channel::makeAnonymousPair();
    REQUIRE(Pair);
    auto& [A, B] = *Pair;

    std::string const Payload = "frame-payload";
    auto Sent = platform::sendFrame(
        A, 7, std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Payload.data()), Payload.size()));
    REQUIRE(Sent);
    REQUIRE(*Sent == 7);

    auto Received = platform::recvFrame(B);
    REQUIRE(Received);
    REQUIRE(Received->Type == 7);
    REQUIRE(std::string_view(
        reinterpret_cast<char const*>(Received->Payload.data()),
        Received->Payload.size()) == Payload);
}

TEST_CASE("ipc: crc32 标准校验向量") {
    // CRC32("123456789") == 0xCBF43926 (IEEE 标准向量)
    std::string const Text = "123456789";
    REQUIRE(platform::crc32(std::span<std::byte const>(
        reinterpret_cast<std::byte const*>(Text.data()), Text.size()))
        == 0xCBF43926u);
}

TEST_CASE("ipc: 命名通道跨进程帧往返") {
    std::string const Name = makeUniqueName("channel");

    // 服务端 create 阻塞至连接: 先在异步任务中创建, 再拉起客户端子进程
    auto ChannelFuture = std::async(std::launch::async,
        [&Name] { return duplex_channel::create(Name); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    platform::spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {"--pebble-child", "--channel-roundtrip", Name};
    auto Child = process::spawn(Spec);
    REQUIRE(Child);

    auto ChannelResult = ChannelFuture.get();
    REQUIRE(ChannelResult);
    duplex_channel Channel = std::move(*ChannelResult);

    std::string const Payload = "roundtrip-payload";
    auto Sent = platform::sendFrame(
        Channel, 11, std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Payload.data()), Payload.size()));
    REQUIRE(Sent);

    auto Echoed = platform::recvFrame(Channel);
    REQUIRE(Echoed);
    REQUIRE(Echoed->Type == 12); // 子进程回帧: Type + 1
    REQUIRE(std::string_view(
        reinterpret_cast<char const*>(Echoed->Payload.data()),
        Echoed->Payload.size()) == Payload);

    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);
}

TEST_CASE("ipc: shared_file_mapping 双端共享与只扩展语义") {
    std::filesystem::path const Path = makeTempMappingPath();

    auto Created = platform::createSharedFileMapping(Path.string(), 4096);
    REQUIRE(Created);
    auto Opened = platform::openSharedFileMapping(Path.string(), 4096);
    REQUIRE(Opened);

    std::string_view const Message = "ping";
    std::memcpy(Created->Base, Message.data(), Message.size() + 1);
    REQUIRE(std::string_view(static_cast<char const*>(Opened->Base)) == "ping");

    // 已存在更大文件时 create 较小尺寸: 文件不收缩, 原有视图仍有效
    auto Larger = platform::createSharedFileMapping(Path.string(), 8192);
    REQUIRE(Larger);
    REQUIRE(std::string_view(static_cast<char const*>(Opened->Base)) == "ping");
    auto Reopened = platform::openSharedFileMapping(Path.string(), 8192);
    REQUIRE(Reopened);

    // MinSize 守卫: 超出实际尺寸必须失败
    auto TooLarge = platform::openSharedFileMapping(Path.string(), 16384);
    REQUIRE_FALSE(TooLarge);

    platform::closeSharedFileMapping(*Reopened);
    platform::closeSharedFileMapping(*Larger);
    platform::closeSharedFileMapping(*Opened);
    platform::closeSharedFileMapping(*Created);
    std::error_code ErrorCode;
    std::filesystem::remove(Path, ErrorCode);
}

TEST_CASE("ipc: wakeup 超时与跨进程信号") {
    std::string const Name = makeUniqueName("wakeup");

    auto NamedWakeup = platform::wakeup::create(Name);
    REQUIRE(NamedWakeup);
    REQUIRE_FALSE(NamedWakeup->wait(200)); // 无人触发 → 超时

    // 子进程打开并触发, 本端收到
    platform::spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {"--pebble-child", "--signal-wakeup", Name};
    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);
    REQUIRE(NamedWakeup->wait(5000));
}

TEST_CASE("ipc: wakeup 子进程等待父进程触发") {
    std::string const Name = makeUniqueName("wakeup");

    auto NamedWakeup = platform::wakeup::create(Name);
    REQUIRE(NamedWakeup);

    auto Stdout = platform::pipe::make();
    REQUIRE(Stdout);
    platform::spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {"--pebble-child", "--wait-wakeup", Name, "5000"};
    Spec.StandardOutput = &*Stdout;
    auto Child = process::spawn(Spec);
    REQUIRE(Child);

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    REQUIRE(NamedWakeup->signal());

    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);

    std::string Output;
    std::array<std::byte, 64> Buffer{};
    for (;;) {
        auto Read = Stdout->read(Buffer);
        REQUIRE(Read);
        if (Read->IsEof) {
            break;
        }
        Output.append(reinterpret_cast<char const*>(Buffer.data()),
                      Read->Transferred);
    }
    REQUIRE(Output == "signaled\n");
}

TEST_CASE("ipc: shared_file_mapping 跨进程文本往返") {
    std::filesystem::path const Path = makeTempMappingPath();
    auto Created = platform::createSharedFileMapping(Path.string(), 64);
    REQUIRE(Created);
    std::string_view const Message = "shared-hello";
    std::memcpy(Created->Base, Message.data(), Message.size() + 1);

    auto Stdout = platform::pipe::make();
    REQUIRE(Stdout);
    platform::spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {"--pebble-child", "--shm-echo", Path.string()};
    Spec.StandardOutput = &*Stdout;
    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);

    std::string Output;
    std::array<std::byte, 64> Buffer{};
    for (;;) {
        auto Read = Stdout->read(Buffer);
        REQUIRE(Read);
        if (Read->IsEof) {
            break;
        }
        Output.append(reinterpret_cast<char const*>(Buffer.data()),
                      Read->Transferred);
    }
    REQUIRE(Output == std::string(Message) + "\n");

    platform::closeSharedFileMapping(*Created);
    std::error_code ErrorCode;
    std::filesystem::remove(Path, ErrorCode);
}

TEST_CASE("ipc: interprocess_mutex 加锁语义") {
    std::filesystem::path const Path = makeTempMappingPath();
    auto Block = platform::createSharedFileMapping(Path.string(), 4096);
    REQUIRE(Block);

    auto Made = interprocess_mutex::makeInBlock(*Block, 128);
    if (!Made) { FAIL(Made.error().What); }
    auto Opened = interprocess_mutex::openInBlock(*Block, 128);
    REQUIRE(Opened);

    REQUIRE(Made->lock());
    Made->unlock();
    REQUIRE(Made->tryLock());
    Made->unlock();
    REQUIRE(Opened->tryLock()); // 另一视图同锁
    Opened->unlock();

    // 越界/未对齐偏移必须被拒绝
    auto BadOffset = interprocess_mutex::makeInBlock(*Block, 1);
    REQUIRE_FALSE(BadOffset);

    platform::closeSharedFileMapping(*Block);
    std::error_code ErrorCode;
    std::filesystem::remove(Path, ErrorCode);
}

TEST_CASE("ipc: spsc_ring 环绕与空满判定") {
    spsc_ring<u64, 4> Ring;
    REQUIRE(Ring.capacity() == 4);
    REQUIRE(Ring.isEmpty());

    for (u64 I = 0; I < 4; ++I) {
        REQUIRE(Ring.tryPush(I));
    }
    REQUIRE_FALSE(Ring.tryPush(99)); // 满
    REQUIRE_FALSE(Ring.isEmpty());

    for (u64 I = 0; I < 4; ++I) {
        u64 Value = 0;
        REQUIRE(Ring.tryPop(Value));
        REQUIRE(Value == I);
    }
    u64 Dummy = 0;
    REQUIRE_FALSE(Ring.tryPop(Dummy)); // 空
    REQUIRE(Ring.isEmpty());

    // 环绕: 再填 6 个取 6 个(跨过 4 的边界)
    for (u64 I = 0; I < 6; ++I) {
        REQUIRE(Ring.tryPush(I + 100));
        u64 Value = 0;
        REQUIRE(Ring.tryPop(Value));
        REQUIRE(Value == I + 100);
    }
}

TEST_CASE("ipc: shared_spsc_ring 跨映射视图收发") {
    std::filesystem::path const Path = makeTempMappingPath();
    usize const BlockSize = 4096;
    // 偏移须对齐环对象(各平台 CacheLineSize 不同, 直接取 alignof)
    constexpr usize RingOffset = alignof(platform::shared_spsc_ring<u64>);

    auto Block = platform::createSharedFileMapping(Path.string(), BlockSize);
    REQUIRE(Block);

    auto Created = platform::makeSharedSpscRing<u64>(*Block, RingOffset, 8);
    REQUIRE(Created);
    auto* Producer = *Created;
    REQUIRE(Producer->getCapacity() == 8);
    REQUIRE(Producer->isEmpty());

    // 第二视图: 同一文件再映射一次(本进程内地址通常不同), 验证自相对
    // 指针跨映射基址正确解析 —— 跨进程时双方映射基址差异同此原理
    auto SecondView = platform::openSharedFileMapping(Path.string(), BlockSize);
    REQUIRE(SecondView);
    auto* Consumer = platform::openSharedSpscRing<u64>(*SecondView, RingOffset);
    REQUIRE(Consumer != nullptr);

    for (u64 I = 0; I < 8; ++I) {
        REQUIRE(Producer->tryPush(I));
    }
    REQUIRE_FALSE(Producer->tryPush(99u)); // 满
    REQUIRE(Consumer->isFull());

    for (u64 I = 0; I < 8; ++I) {
        auto Value = Consumer->tryPop();
        REQUIRE(Value);
        REQUIRE(*Value == I);
    }
    REQUIRE_FALSE(Consumer->tryPop()); // 空
    REQUIRE(Producer->isEmpty());

    // 头魔数校验: 空块偏移处打开应失败
    auto BadBlock = platform::createSharedFileMapping(
        (Path.string() + "-empty"), 4096);
    REQUIRE(BadBlock);
    REQUIRE(platform::openSharedSpscRing<u64>(*BadBlock, 0) == nullptr);
    platform::closeSharedFileMapping(*BadBlock);
    std::error_code ErrorCode;
    std::filesystem::remove(Path.string() + "-empty", ErrorCode);

    platform::closeSharedFileMapping(*Block);
    platform::closeSharedFileMapping(*SecondView);
    std::filesystem::remove(Path, ErrorCode);
}

int main(int Argc, char** Argv) {
    if (Argc >= 2 && std::string_view(Argv[1]) == "--pebble-child") {
        return pebble::infra::test::runChildScenario(Argc, Argv);
    }
    return Catch::Session().run(Argc, Argv);
}
