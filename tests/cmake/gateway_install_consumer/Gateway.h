// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <gamenet/broadcast/BroadcastDispatcher.h>
#include <gamenet/broadcast/BroadcastRouter.h>
#include <gamenet/core/net/EventLoop.h>
#include <gamenet/core/net/TcpConnection.h>
#include <gamenet/core/net/TcpServer.h>
#include <gamenet/game_logic/LogicLoop.h>
#include <gamenet/game_session/SessionManager.h>
#include <gamenet/protocol/PacketFramer.h>
#include <gamenet/transport/TcpTransportEndpoint.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#define GW_CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d gateway check failed: %s\n", __FILE__, __LINE__, #expr); \
    std::abort(); \
} } while (false)

namespace gateway {
#ifdef GATEWAY_RECOVERY_STORAGE
namespace recovery_storage {
void markResident();
}
#endif
namespace net = gamenet::net;
namespace game = gamenet::game_logic;
namespace session = gamenet::game_session;
namespace broadcast = gamenet::broadcast;
namespace transport = gamenet::transport;
using namespace std::chrono_literals;
using Id = std::uint64_t;
using Endpoint = std::shared_ptr<transport::TransportEndpoint>;
using Clock = session::SessionManager::Clock;

// Only the external coordinator waits on a cross-loop call.
template<class F>
auto on(net::EventLoop& loop, F task) {
    GW_CHECK(!loop.isInLoopThread());
    auto work = std::make_shared<std::packaged_task<std::invoke_result_t<F>()>>(std::move(task));
    auto result = work->get_future();
    GW_CHECK(loop.executor().post([work] { (*work)(); }) == net::PostResult::Accepted);
    GW_CHECK(result.wait_for(5s) == std::future_status::ready);
    return result.get();
}

void logicPressure();
void broadcastPressure();
void handoffPressure();
void forcedStop(bool upgrade);
void pendingStop();
void interruptedStop();

enum class Stage { None, Queued, Handler, Management, Owner, Plan, Dispatch };
enum class Pressure { None, SlowReader, LogicQueue, Isolation };
inline constexpr std::size_t blockBytes = 16 * 1024;
inline constexpr std::size_t bulkBytes = 256 * blockBytes;
inline constexpr std::size_t batchBytes = 64 * blockBytes;
static_assert(bulkBytes / batchBytes == 4 && bulkBytes % batchBytes == 0);

#ifdef GATEWAY_ALLOCATION_PROBE
namespace probe {
void select(bool original);
std::size_t segment();
void beginBulk();
void enterSend();
void leaveSend();
void sample(std::size_t ticket);
}
#endif

// One test-only worker pause per gate. No gateway lock is held. The
// external coordinator owns the gate and outlives both worker groups.
class TestGate {
public:
    void pause() {
        GW_CHECK(!entered_.exchange(true));
        GW_CHECK(resumed_.wait_for(10s) == std::future_status::ready);
    }
    bool entered() const { return entered_.load(); }
    void release() {
        GW_CHECK(entered());
        release_.set_value();
    }
private:
    std::atomic<bool> entered_{false};
    std::promise<void> release_;
    std::future<void> resumed_{release_.get_future()};
};

struct QueueGates {
    TestGate handling, posted;
};

struct Options {
    bool holdBinding{};
    std::size_t burstBytes{};
    Stage stage{Stage::None};
    Pressure pressure{Pressure::None};
    bool continuous{};
    bool churn{};
    bool resources{};
    bool soak{};
    bool tcpClients{};
    bool recovery{};
    bool sessions{};
    bool burst{};
    unsigned instance{};
    std::uint16_t port{};
    bool endurance{};

    const char* clientStage() const {
        if (endurance) return "cr6";
        return instance ? "cr5" : burst ? "cr4" : sessions ? "cr3" : recovery ? "cr2" : "cr1";
    }
    bool holdReply(Id request) const {
        return (stage == Stage::Owner && request == 1) || (sessions && request == 8);
    }

    bool sustainedOutput() const { return isolation() || soak || burst; }
    std::size_t targets() const { return soak ? 8U : 2U; }

    bool isolation() const { return pressure == Pressure::Isolation; }
    bool bulkOutput() const { return pressure == Pressure::SlowReader || sustainedOutput(); }

    bool rebindUnderPressure() const {
        return stage == Stage::Management && pressure == Pressure::SlowReader;
    }
};

struct RestartTicket {
    unsigned instance{};
    Id session{}, transport{}, generation{}, request{};
    std::string payload;
    bool operator==(const RestartTicket&) const = default;
};

// Value evidence returned to the external coordinator. No session or loop
// object is exposed through this snapshot.
struct Observations {
    std::size_t connections{}, baseConnections{}, online{}, buffered{}, submitted{}, outputs{}, unicasts{};
    std::size_t pendingFrames{}, pendingBytes{}, frameLimit{}, byteLimit{};
    std::size_t cancelled{}, stale{}, bound{}, disconnected{};
    std::size_t lateDisconnects{}, logicDrops{}, managementDrops{}, ownerDrops{};
    std::size_t offlineTargets{}, completedBroadcasts{}, outstandingTasks{};
    std::size_t highWater{}, pendingScopes{}, queueDepth{}, queueBytes{}, queueFull{};
    std::size_t waiting{}, reserved{};
    bool gateEntered{}, readyToReplace{};
    Id attempt{};
    std::map<Id, std::vector<std::size_t>> batches;
    std::map<Id, std::size_t> continuations;
};

// The coordinator constructs and retires the fixture on management. Logic
// setup/retirement run on L, strictly outside the command submission window.
class Gateway {
public:
    Gateway(net::EventLoop& management, net::EventLoop& logic, Options options, TestGate& gate);
    void startLogic();
    net::InetAddress start();
    Observations observe() const;
    bool onlineSettled(std::size_t live, std::size_t retired);
    void checkClientPaths(std::thread::id clientOwner) const;
    void checkResidents(unsigned pulses) const;
    void releaseOldOutput();
    void finishRefresh();
    void holdLogins();
    void checkLogins(bool release);
    void checkBurstQueue(bool bytes, unsigned rejects, bool release);
    bool finishBinding(Id id);
    net::TcpServerStopFuture stopOriginal(RestartTicket& old);
    void replayRestart(const RestartTicket& old);
    std::shared_ptr<TestGate> armHandler();
    std::shared_ptr<QueueGates> armQueue();
    void checkFull(std::size_t depth, std::size_t bytes, std::size_t rejects) const;
    std::shared_ptr<TestGate> pauseFirstOwner();
    void reserveFirstOwner();
    bool checkPartial(bool released);
    void beginExpiry();
    void expirePair(std::size_t remaining);
    std::string resourceSnapshot(bool quiet);
    void replayOffline();
    void resumeManagement();
    std::future<void> checkSlowReader(bool paused) const;
    void advance(std::chrono::milliseconds offset, std::size_t expected);
    net::TcpServerStopFuture stop(std::size_t expectedOnline, std::size_t commands, bool pendingOutput);
    net::TcpServerStopFuture observeStop();
    void retireLogic(std::size_t commands);
    void verifyReleased(std::size_t peers, std::size_t broadcasts);

private:
    enum class Phase { Waiting, Binding, Online, Closing };
    struct Client {
        static constexpr std::size_t maxFrames = 2;
        static constexpr std::size_t maxBytes = 8;
        Endpoint endpoint;
        std::weak_ptr<net::TcpConnection> connection;
        Phase phase{Phase::Waiting};
        std::string player;
        session::SessionBinding binding;
        std::vector<std::string> pending;
        std::size_t bytes{};
        std::size_t buffered{};
        net::TimerId timer;
    };
    struct Stream;
    void configurePressure();
    void checkDrainedConnection(const net::TcpConnectionPtr& conn, Id id) const;
    void checkOutputBudgets(bool paused) const;
    void connectionChanged(const net::TcpConnectionPtr& connection);
    void decode(const std::shared_ptr<Stream>& stream, std::string_view bytes);
    void disconnect(Id id, std::optional<net::TcpConnectionCloseInfo> info);
    void retireBinding(Id id, const session::SessionBinding& binding);
    void receive(Id id, std::string frame);
    void clearPending(Client& client);
    void submit(Client& client, std::string payload);
    void output(game::GameCommand command);
    void consume(game::GameCommand command);
    RestartTicket ticket() const;
    enum class Action { Heartbeat, Offline, Reply };
    bool applyRestart(const RestartTicket& message, Action action);
    void reply(const Client& client, std::string payload, Id request = 0);
    void fanout(std::string payload);
    void dispatch(broadcast::BroadcastPlan plan);
    void checkReservation() const;
    void checkBudgetEmpty(bool accepting, std::size_t owners) const;
    void checkReplacement() const;
    void checkBroadcastMetric(const broadcast::BroadcastMetric& metric);
    bool settleWindow();
    static void record(const char* stage, const session::SessionBinding& binding, Id request,
                       std::size_t bytes, std::thread::id thread = std::this_thread::get_id());
    void guestBound(const Client& client, const session::SessionBinding& prior);
    void sessionBound(const Client& client, const session::SessionBinding& prior);
    void beginRefresh(const Client& client);
    bool sessionBroadcastSettled() const;
    void burstBound(const Client& client, const session::SessionBinding& prior);
    void burstClosed(Id id, const Client& client, net::TcpConnectionCloseInfo info);
    bool reclaimBurst(std::size_t retired);
    void guestClosed(Id id, const Client& client, net::TcpConnectionCloseInfo info);
    void sweepGuest();
    bool pruneGuests(std::size_t retired);
    bool pruneWave(std::size_t retired);
    bool prunePressure(std::size_t retired);
    void trackResources();
    void checkPressureClose(Id id, const Client& client, net::TcpConnectionCloseInfo info);

    net::EventLoop& management_;
    net::EventLoop& logicOwner_;
    const Options options_;
    TestGate& gate_;
    const Clock::time_point epoch_{Clock::now()};
    Clock::time_point now_{epoch_};
    std::unique_ptr<game::LogicLoop> logic_;
    std::thread::id logicThread_;
    std::size_t handled_{};  // L only
    std::shared_ptr<TestGate> handlerGate_;  // L only, one per executing A
    std::size_t revokedHandlers_{};  // L only
    std::shared_ptr<QueueGates> queueGates_;  // L only
    Id lastHandler_{};  // L only
    std::atomic<Id> nextId_{1};
    std::atomic<bool> running_{false};
    std::atomic<std::size_t> sent_{0};
    std::atomic<std::size_t> highWater_{0};
    std::atomic<std::size_t> workersStarted_{0};
    std::array<std::promise<void>, 2> workerExits_;
    std::atomic<std::size_t> ownerDrops_{0};
    session::SessionBinding original_, replacement_;
    session::SessionBinding beforeRefresh_;
    std::weak_ptr<const session::PlayerSession> firstSession_;
    std::size_t refreshes_{};
    std::optional<session::SessionBinding> deferredOffline_;
    std::optional<game::GameCommand> heldOutput_;
    // CR4/5, management only. A fresh login group and up to two committed results.
    std::optional<std::vector<Id>> waiting_;
    std::vector<game::GameCommand> reserved_;
    std::optional<broadcast::BroadcastPlan> heldPlan_;
    Id heldOwner_{};
    std::size_t heldBytes_{};
    session::SessionManager sessions_;
    broadcast::BroadcastRouter router_;
    broadcast::BroadcastDispatcher dispatcher_;
    std::vector<std::shared_ptr<broadcast::DispatchProgress>> progress_;
    gamenet::protocol::PacketFramer encoder_;
    // OL5 only. Published before startup and released after both N exits.
    std::string soakFrame_;
    Observations seen_;
    std::map<Id, Client> clients_;
    std::map<Id, std::thread::id> owners_;
    std::map<Id, std::size_t> scheduled_, delivered_;
    std::vector<std::weak_ptr<net::TcpConnection>> connections_;
    std::vector<std::weak_ptr<transport::TransportEndpoint>> endpoints_;
    std::vector<std::weak_ptr<int>> timers_;
    std::vector<std::string> players_;
    // OL2 lifetime totals and current round only, all owned by M.
    std::size_t retired_{}, rebounds_{}, expiredGuests_{}, resetGuests_{};
    std::map<Id, session::SessionBinding> late_;
    std::vector<std::weak_ptr<const session::PlayerSession>> guestSessions_;
    // OL3 management-owned probes. The seed holds one owner reservation
    // across a separate two-target dispatch.
    Id lastOutput_{};
    std::size_t expiring_{}, byteRejects_{};
    std::shared_ptr<broadcast::DispatchProgress> seed_;
    struct PhasePeaks {
        std::size_t connections{}, sessions{}, work{}, framing{};
        std::size_t transports{}, guests{}, progress{}, weak{};
    } peaks_;
    net::TcpServer server_;
};

}  // namespace gateway
