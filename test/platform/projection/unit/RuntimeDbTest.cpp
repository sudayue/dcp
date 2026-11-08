/**
 * @file RuntimeDbTest.cpp
 * @brief RuntimeDb 格式15只写运维投影测试
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "node/NodeDirectory.h"
#include "projection/NodeProjection.h"
#include "projection/RuntimeDb.h"
#include "support/ExecutionFixture.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {

class ReadOnlyDb final
{
public:
    explicit ReadOnlyDb(const std::filesystem::path& path)
    {
        sqlite3* database = nullptr;
        const auto result = sqlite3_open_v2(path.c_str(), &database, SQLITE_OPEN_READONLY, nullptr);
        m_db.reset(database);
        if (result != SQLITE_OK) {
            m_db.reset();
        }
    }

    bool IsOpen() const { return m_db != nullptr; }

    std::int64_t Int64(const std::string& sql) const
    {
        sqlite3_stmt* statement = nullptr;
        if (m_db == nullptr || sqlite3_prepare_v2(m_db.get(), sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return -1;
        }
        const std::int64_t value = sqlite3_step(statement) == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : -1;
        sqlite3_finalize(statement);
        return value;
    }

    std::string Text(const std::string& sql) const
    {
        sqlite3_stmt* statement = nullptr;
        if (m_db == nullptr || sqlite3_prepare_v2(m_db.get(), sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return {};
        }
        std::string value;
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* text = sqlite3_column_text(statement, 0);
            if (text != nullptr) {
                value = reinterpret_cast<const char*>(text);
            }
        }
        sqlite3_finalize(statement);
        return value;
    }

    std::vector<std::string> ColumnNames(const std::string& table) const
    {
        std::vector<std::string> columns;
        sqlite3_stmt* statement = nullptr;
        const std::string query = "PRAGMA table_info(" + table + ")";
        if (m_db == nullptr || sqlite3_prepare_v2(m_db.get(), query.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return columns;
        }
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* name = sqlite3_column_text(statement, 1);
            if (name != nullptr) {
                columns.emplace_back(reinterpret_cast<const char*>(name));
            }
        }
        sqlite3_finalize(statement);
        return columns;
    }

private:
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> m_db{nullptr, &sqlite3_close};
};

class RuntimeDbTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() / ("dcp_runtime_db_" + std::to_string(getpid()) + ".db");
        RemoveFiles();
    }

    void TearDown() override { RemoveFiles(); }

    void RemoveFiles()
    {
        std::error_code error;
        std::filesystem::remove(m_dbPath, error);
        std::filesystem::remove(m_dbPath.string() + "-wal", error);
        std::filesystem::remove(m_dbPath.string() + "-shm", error);
    }

    RuntimeDbOptions MakeOptions(std::string mode = "master") const
    {
        RuntimeDbOptions options;
        options.dbPath = m_dbPath;
        options.mode = std::move(mode);
        return options;
    }

    static NodeSnapshot MakeWorker(
        const std::string& endpoint, std::uint64_t sequence, std::vector<PluginAdvertisement> descriptors = {},
        bool online = false, const std::function<void(std::vector<PluginInstanceAdvertisement>&)>& configure = {}
    )
    {
        std::vector<PluginInstanceAdvertisement> instances;
        for (std::size_t index = 0; index < descriptors.size(); ++index) {
            instances.push_back(
                {GenerateUuidV4(), "127.0.0.1:" + std::to_string(9000 + index), "实例" + std::to_string(index),
                 dcp::test::AdvertisePublication(std::move(descriptors[index]))}
            );
        }
        if (configure) {
            configure(instances);
        }
        return {{endpoint, "test-worker-instance"}, sequence, std::move(instances), online};
    }

    static PluginAdvertisement MakePlugin(std::int64_t id)
    {
        auto plugin = test::TestDescriptor("test.model." + std::to_string(id));
        plugin.displayName = "模型" + std::to_string(id);
        return plugin;
    }

    std::filesystem::path m_dbPath;
};

TEST(RuntimeSnapshotTest, ComparesBothSourcesByValueAndPreservesNodeOrder)
{
    PluginInstanceAdvertisement instance;
    instance.instanceName = "acoustic";
    const NodeSnapshot cluster{{"node", "instance"}, 1, {instance}, true};
    const NodeSnapshot local{{"local", "instance"}, 2, {instance}, true};
    const RuntimeSnapshot original{{cluster, local}, local};
    RuntimeSnapshot independent{
        {{{"node", "instance"}, 1, {instance}, true}, {{"local", "instance"}, 2, {instance}, true}},
        NodeSnapshot{{"local", "instance"}, 2, {instance}, true}
    };
    ASSERT_NE(original.local->instanceSnapshot, independent.local->instanceSnapshot);
    EXPECT_EQ(original, independent);
    independent.local.reset();
    EXPECT_NE(original, independent);
    independent = original;
    ++independent.local->sequence;
    EXPECT_NE(original, independent);
    independent = original;
    std::swap(independent.cluster[0], independent.cluster[1]);
    EXPECT_NE(original, independent);
}

TEST_F(RuntimeDbTest, InitializeCreatesReadyZeroMetaWithVersionFifteen)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.IsAvailable());

    ReadOnlyDb reader(m_dbPath);
    ASSERT_TRUE(reader.IsOpen());
    EXPECT_EQ(15, reader.Int64("PRAGMA user_version"));
    EXPECT_EQ("dcp.platform.runtime.v15", reader.Text("SELECT projection_kind FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(getpid(), reader.Int64("SELECT owner_pid FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ("master", reader.Text("SELECT mode FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));

    db.Close();
    EXPECT_FALSE(db.IsAvailable());
}

TEST_F(RuntimeDbTest, RebuildsManagedVersionsOnlyWithMatchingMarker)
{
    for (const int version : {7, 8, 9, 10, 11, 12, 13, 14, 15}) {
        RemoveFiles();
        sqlite3* raw = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &raw));
        const std::string setup = "PRAGMA user_version=" + std::to_string(version) +
                                  ";CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT);"
                                  "INSERT INTO runtime_meta VALUES(1,'dcp.platform.runtime.v" +
                                  std::to_string(version) +
                                  "');CREATE TABLE stale_data(value TEXT);INSERT INTO stale_data VALUES('旧投影');";
        const int setupResult = sqlite3_exec(raw, setup.c_str(), nullptr, nullptr, nullptr);
        const int closeResult = sqlite3_close(raw);
        ASSERT_EQ(SQLITE_OK, setupResult);
        ASSERT_EQ(SQLITE_OK, closeResult);

        RuntimeDb projection(MakeOptions());
        ASSERT_EQ(RuntimeDbInitResult::kReady, projection.Initialize(getpid()));
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ(15, reader.Int64("PRAGMA user_version"));
        EXPECT_EQ("dcp.platform.runtime.v15", reader.Text("SELECT projection_kind FROM runtime_meta"));
        EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM sqlite_master WHERE name='stale_data'"));
    }
}

TEST_F(RuntimeDbTest, PreservesMismatchedAndUnknownProjectionMarkers)
{
    const std::vector<std::pair<int, std::string>> markers{
        {7, "dcp.platform.runtime.v8"},  {8, "dcp.platform.runtime.v7"},   {8, "other.runtime.v8"},         {8, ""},
        {9, "dcp.platform.runtime.v12"}, {15, "dcp.platform.runtime.v14"}, {14, "dcp.platform.runtime.v15"}
    };
    for (const auto& [version, marker] : markers) {
        RemoveFiles();
        sqlite3* raw = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &raw));
        const std::string setup = "PRAGMA user_version=" + std::to_string(version) +
                                  ";CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT);"
                                  "INSERT INTO runtime_meta VALUES(1,'" +
                                  marker +
                                  "');CREATE TABLE user_data(value TEXT);INSERT INTO user_data VALUES('保留数据');";
        const int setupResult = sqlite3_exec(raw, setup.c_str(), nullptr, nullptr, nullptr);
        const int closeResult = sqlite3_close(raw);
        ASSERT_EQ(SQLITE_OK, setupResult);
        ASSERT_EQ(SQLITE_OK, closeResult);

        RuntimeDb projection(MakeOptions());
        EXPECT_EQ(RuntimeDbInitResult::kProjectionUnavailable, projection.Initialize(getpid()));
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ(version, reader.Int64("PRAGMA user_version"));
        EXPECT_EQ(marker, reader.Text("SELECT projection_kind FROM runtime_meta"));
        EXPECT_EQ("保留数据", reader.Text("SELECT value FROM user_data"));
    }
}

TEST_F(RuntimeDbTest, PreservesProjectionMarkerWithEmbeddedNullSuffix)
{
    for (const int version : {10, 11, 12, 14, 15}) {
        RemoveFiles();
        std::string marker = "dcp.platform.runtime.v" + std::to_string(version);
        marker.push_back('\0');
        marker.append("foreign");
        {
            sqlite3* raw = nullptr;
            ASSERT_EQ(sqlite3_open(m_dbPath.c_str(), &raw), SQLITE_OK);
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, &sqlite3_close);
            const auto setup = "PRAGMA user_version=" + std::to_string(version) +
                               ";CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT);"
                               "CREATE TABLE user_data(value TEXT);INSERT INTO user_data VALUES('保留数据');";
            ASSERT_EQ(sqlite3_exec(raw, setup.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
            sqlite3_stmt* prepared = nullptr;
            ASSERT_EQ(
                sqlite3_prepare_v2(raw, "INSERT INTO runtime_meta VALUES(1,?)", -1, &prepared, nullptr), SQLITE_OK
            );
            const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> insert(prepared, &sqlite3_finalize);
            ASSERT_EQ(
                sqlite3_bind_text(prepared, 1, marker.data(), static_cast<int>(marker.size()), SQLITE_TRANSIENT),
                SQLITE_OK
            );
            ASSERT_EQ(sqlite3_step(prepared), SQLITE_DONE);
        }
        RuntimeDb projection(MakeOptions());
        EXPECT_EQ(projection.Initialize(getpid()), RuntimeDbInitResult::kProjectionUnavailable);
        EXPECT_FALSE(projection.IsAvailable());
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ(reader.Int64("PRAGMA user_version"), version);
        EXPECT_EQ(
            reader.Int64("SELECT length(CAST(projection_kind AS BLOB)) FROM runtime_meta"),
            static_cast<std::int64_t>(marker.size())
        );
        EXPECT_EQ(
            reader.Text("SELECT hex(substr(CAST(projection_kind AS BLOB),-8)) FROM runtime_meta"), "00666F726569676E"
        );
        EXPECT_EQ(reader.Text("SELECT value FROM user_data"), "保留数据");
    }
}

TEST_F(RuntimeDbTest, PreservesOldSchemaAndNonProjectionFilesAtExplicitPath)
{
    sqlite3* raw = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &raw));
    ASSERT_EQ(
        SQLITE_OK,
        sqlite3_exec(
            raw, "CREATE TABLE user_data(value TEXT);INSERT INTO user_data VALUES('保留数据');PRAGMA user_version=5;",
            nullptr, nullptr, nullptr
        )
    );
    sqlite3_close(raw);
    RuntimeDb projection(MakeOptions());
    EXPECT_EQ(projection.Initialize(getpid()), RuntimeDbInitResult::kProjectionUnavailable);
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("PRAGMA user_version"), 5);
    EXPECT_EQ(reader.Text("SELECT value FROM user_data"), "保留数据");
}
TEST_F(RuntimeDbTest, ProjectsFullOperationDefinitionAndEnabledSubsetForActualInstance)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    auto descriptor = MakePlugin(1);
    descriptor.contract.operations[0].inputEncoding = PayloadEncoding::kJson;
    descriptor.contract.operations[0].outputEncoding = PayloadEncoding::kBinary;
    descriptor.contract.operations[0].outputEncodings = {PayloadEncoding::kBinary};
    auto compute = descriptor.contract.operations[0];
    compute.name = "solve";

    compute.inputEncoding = PayloadEncoding::kCbor;
    compute.outputEncoding = PayloadEncoding::kCbor;
    compute.outputEncodings = {PayloadEncoding::kCbor};
    descriptor.contract.operations.push_back(compute);
    auto worker = MakeWorker("worker-a", 1, {descriptor}, true, [](auto& instances) {
        instances[0].advertisement.enabledOperations = {
            {*FindPluginOperation(instances[0].advertisement.contract.operations, "solve"), 1024, 2048}
        };
        instances[0].advertisement.maxLiveSessions = 64;
    });
    ASSERT_TRUE(db.ReconcileNodes({worker}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM operation_runtime"), 2);
    EXPECT_EQ(reader.Int64("SELECT enabled FROM operation_runtime WHERE operation='solve'"), 1);
    EXPECT_EQ(reader.Int64("SELECT max_result_bytes FROM operation_runtime WHERE operation='solve'"), 2048);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM operation_runtime WHERE enabled=0"), 1);
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM operation_runtime WHERE enabled=0 AND "
                     "max_input_bytes IS NULL AND max_result_bytes IS NULL"),
        1
    );
    EXPECT_EQ(reader.Text("SELECT plugin_instance_id FROM plugin_runtime"), worker.Instances()[0].instanceId);
    EXPECT_EQ(reader.Int64("SELECT effective_max_live_sessions FROM plugin_runtime"), 64);
    EXPECT_EQ(reader.Text("SELECT input_encoding FROM operation_runtime WHERE operation='solve'"), "cbor");
    EXPECT_EQ(reader.Text("SELECT output_encoding FROM operation_runtime WHERE operation='solve'"), "cbor");
}
TEST_F(RuntimeDbTest, BatchWritesKeepOptionalValuesIndependentBetweenRows)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    auto descriptor = MakePlugin(1);
    auto disabled = descriptor.contract.operations.front();
    disabled.name = "disabled";
    descriptor.contract.operations.push_back(disabled);
    auto worker = MakeWorker("worker-a", 1, {descriptor, MakePlugin(2)}, true, [](auto& instances) {
        instances.front().processId = 1234;
        instances.front().processStartTicks = 5678;
        instances.front().advertisement.enabledOperations.resize(1);
    });

    ASSERT_TRUE(db.ReconcileNodes({worker}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 2);
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE process_id=1234 AND process_start_ticks=5678"), 1
    );
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE process_id IS NULL AND process_start_ticks IS NULL"), 1
    );
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM operation_runtime"), 3);
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM operation_runtime WHERE operation='disabled' AND enabled=0 "
                     "AND max_input_bytes IS NULL AND max_result_bytes IS NULL"),
        1
    );
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM operation_runtime WHERE enabled=1 "
                     "AND max_input_bytes IS NOT NULL AND max_result_bytes IS NOT NULL"),
        2
    );
}

TEST_F(RuntimeDbTest, PublishedAndEffectiveCapacityAreDistinctAndUnreportedQueuesStayUnknown)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    auto snapshot = MakeWorker("worker-a", 1, {MakePlugin(1)}, true, [](auto& instances) {
        auto& advertisement = instances.front().advertisement;
        advertisement.publishedLimits.maxActiveExecutions = 8;
        advertisement.maxActiveExecutions = 2;
    });
    ASSERT_TRUE(db.ReconcileNodes({snapshot}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT published_max_active_executions FROM plugin_runtime"), 8);
    EXPECT_EQ(reader.Int64("SELECT effective_max_active_executions FROM plugin_runtime"), 2);
    EXPECT_EQ(reader.Int64("SELECT effective_max_queued_tasks IS NULL FROM plugin_runtime"), 1);
    EXPECT_EQ(reader.Int64("SELECT effective_max_queued_input_bytes IS NULL FROM plugin_runtime"), 1);
}

TEST_F(RuntimeDbTest, SchemaIncludesCompleteReleaseAndIndependentCapacityProfiles)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));

    ReadOnlyDb reader(m_dbPath);
    const auto workerColumns = reader.ColumnNames("worker_runtime");
    const auto pluginColumns = reader.ColumnNames("plugin_runtime");
    const auto operationColumns = reader.ColumnNames("operation_runtime");
    EXPECT_EQ(
        (std::set<std::string>{"scope", "worker_endpoint", "projection_sequence", "status", "worker_instance_id"}),
        std::set(workerColumns.begin(), workerColumns.end())
    );
    EXPECT_EQ(
        (std::set<std::string>{
            "scope", "worker_endpoint", "plugin_id", "version", "plugin_instance_id", "plugin_endpoint",
            "instance_name", "display_name", "published_max_active_executions", "published_max_queued_tasks",
            "published_max_queued_input_bytes", "published_max_input_bytes", "published_max_result_bytes",
            "effective_max_active_executions", "effective_max_live_sessions", "effective_max_queued_tasks",
            "effective_max_queued_input_bytes", "process_id", "process_start_ticks"
        }),
        std::set(pluginColumns.begin(), pluginColumns.end())
    );
    EXPECT_EQ(
        (std::set<std::string>{
            "scope", "plugin_instance_id", "operation", "input_encoding", "output_encoding", "enabled",
            "max_input_bytes", "max_result_bytes"
        }),
        std::set(operationColumns.begin(), operationColumns.end())
    );
}

TEST_F(RuntimeDbTest, ReadyLifecycleIsExplicitAndIdempotent)
{
    RuntimeDb db(MakeOptions("standalone"));
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));

    ASSERT_TRUE(db.SetReady(true));
    EXPECT_EQ(0, ReadOnlyDb(m_dbPath).Int64("SELECT ready FROM runtime_meta"));
    ASSERT_TRUE(db.ReconcileNodes({}));
    EXPECT_EQ(1, ReadOnlyDb(m_dbPath).Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    ASSERT_TRUE(db.SetReady(true));
    ASSERT_TRUE(db.SetReady(false));
    EXPECT_EQ(0, ReadOnlyDb(m_dbPath).Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    ASSERT_TRUE(db.SetReady(false));
}

TEST_F(RuntimeDbTest, InitialPathFailureRetriesWithSameOwnerAndRequestedReadiness)
{
    const auto blockedParent = std::filesystem::path(m_dbPath.string() + ".parent");
    {
        std::ofstream file(blockedParent);
        file << "阻止创建目录";
    }
    auto options = MakeOptions();
    options.dbPath = blockedParent / "runtime.db";
    RuntimeDb db(options);
    const auto identity = GenerateUuidV4();
    EXPECT_EQ(
        db.Initialize(getpid(), {identity, "execution", "local-node"}), RuntimeDbInitResult::kProjectionUnavailable
    );
    EXPECT_FALSE(db.SetReady(true));
    ASSERT_TRUE(std::filesystem::remove(blockedParent));
    ASSERT_TRUE(db.ReconcileNodes({}, MakeWorker("local-node", 1, {}, true)));
    ReadOnlyDb reader(options.dbPath);
    EXPECT_EQ(identity, reader.Text("SELECT owner_instance_id FROM runtime_meta"));
    EXPECT_EQ("execution", reader.Text("SELECT role FROM runtime_meta"));
    EXPECT_EQ(1, reader.Int64("SELECT ready FROM runtime_meta"));
    db.Close();
    std::filesystem::remove_all(blockedParent);
}

TEST_F(RuntimeDbTest, RegistrationCreatesOfflineWorker)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, OptionalDisplayMetadataIsPreservedWithoutChangingProjectionVersion)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    auto empty = MakePlugin(1);
    empty.displayName.clear();
    auto control = MakePlugin(2);
    control.displayName = std::string("显\0示\n\r\x1b", 10);
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1, {empty, control}, true)}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("PRAGMA user_version"), 15);
    EXPECT_EQ(reader.Text("SELECT display_name FROM plugin_runtime WHERE plugin_id='test.model.1'"), "");
    EXPECT_EQ(
        reader.Text("SELECT hex(display_name) FROM plugin_runtime WHERE plugin_id='test.model.2'"),
        "E698BE00E7A4BA0A0D1B"
    );
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM operation_runtime"), 2);
}

TEST_F(RuntimeDbTest, SnapshotReplacesFullLogicalSet)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 2, {MakePlugin(1), MakePlugin(2)}, true)}));

    {
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ("1.0", reader.Text("SELECT version FROM plugin_runtime WHERE plugin_id='test.model.1'"));
        EXPECT_EQ("模型1", reader.Text("SELECT display_name FROM plugin_runtime WHERE plugin_id='test.model.1'"));
    }

    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 3, {MakePlugin(3)}, true)}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ("test.model.3", reader.Text("SELECT plugin_id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, MissingSessionRetainsOfflineHistoryAndDeletesProfiles)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 2, {MakePlugin(1)}, true)}));
    ASSERT_TRUE(db.ReconcileNodes({}));
    ASSERT_TRUE(db.ReconcileNodes({}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime"));
    EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime"));
}

TEST_F(RuntimeDbTest, OfflineSnapshotKeepsWorkerRowAndDeletesPluginRows)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1, {MakePlugin(1)}, true)}));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 2)}));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));

    // 重复对账不复活离线实例。
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 2)}));
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, SourceIndicatesOriginAndAdapterOnly)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    auto external = MakePlugin(7);
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1, {MakePlugin(1), external}, true)}));
    ReadOnlyDb reader(m_dbPath);
}

TEST_F(RuntimeDbTest, PathAliasesRejectSecondOwnerWithoutChangingProjection)
{
    RuntimeDb first(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, first.Initialize(getpid()));
    ASSERT_TRUE(first.ReconcileNodes({MakeWorker("worker-a", 1, {MakePlugin(7)}, true)}));
    ASSERT_TRUE(first.SetReady(true));
    ASSERT_TRUE(first.ReconcileNodes({MakeWorker("worker-a", 1, {MakePlugin(7)}, true)}));
    const auto alias = m_dbPath.string() + ".alias";
    std::filesystem::create_symlink(m_dbPath, alias);
    for (const auto& path : {m_dbPath, std::filesystem::relative(m_dbPath), std::filesystem::path(alias)}) {
        auto options = MakeOptions("standalone");
        options.dbPath = path;
        RuntimeDb contender(options);
        EXPECT_EQ(RuntimeDbInitResult::kOwnerConflict, contender.Initialize(getpid()));
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ(getpid(), reader.Int64("SELECT owner_pid FROM runtime_meta"));
        EXPECT_EQ(1, reader.Int64("SELECT ready FROM runtime_meta"));
        EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM worker_runtime"));
        EXPECT_EQ("test.model.7", reader.Text("SELECT plugin_id FROM plugin_runtime"));
    }
    std::filesystem::remove(alias);
}

TEST_F(RuntimeDbTest, UnavailableProjectionRetainsOwnershipUntilClose)
{
    RuntimeDb first(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, first.Initialize(getpid()));
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "DROP TABLE runtime_meta", nullptr, nullptr, nullptr));
    ASSERT_EQ(SQLITE_OK, sqlite3_close(external));
    EXPECT_FALSE(first.SetReady(false));
    EXPECT_FALSE(first.IsAvailable());
    RuntimeDb contender(MakeOptions());
    EXPECT_EQ(RuntimeDbInitResult::kOwnerConflict, contender.Initialize(getpid()));
    first.Close();
    EXPECT_TRUE(std::filesystem::exists(m_dbPath.string() + ".lock"));
    EXPECT_EQ(RuntimeDbInitResult::kProjectionUnavailable, contender.Initialize(getpid()));
    EXPECT_TRUE(std::filesystem::exists(m_dbPath));
}

TEST_F(RuntimeDbTest, InitializationFailureAfterLockKeepsOwnership)
{
    std::filesystem::create_directory(m_dbPath);
    std::ofstream(m_dbPath / "occupied") << "非空目录";
    RuntimeDb first(MakeOptions());
    EXPECT_EQ(RuntimeDbInitResult::kProjectionUnavailable, first.Initialize(getpid()));
    RuntimeDb contender(MakeOptions());
    EXPECT_EQ(RuntimeDbInitResult::kOwnerConflict, contender.Initialize(getpid()));
    first.Close();
    std::filesystem::remove_all(m_dbPath);
    EXPECT_EQ(RuntimeDbInitResult::kReady, contender.Initialize(getpid()));
}

TEST_F(RuntimeDbTest, OwnerLockIsCloseOnExec)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    bool found = false;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
        std::error_code error;
        const auto target = std::filesystem::read_symlink(entry.path(), error);
        if (!error && target == m_dbPath.string() + ".lock") {
            const int descriptor = std::stoi(entry.path().filename().string());
            EXPECT_NE(0, fcntl(descriptor, F_GETFD) & FD_CLOEXEC);
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(RuntimeDbTest, AbnormalOwnerExitAllowsTakeoverAcrossProcesses)
{
    std::array<int, 2> descriptors{};
    ASSERT_EQ(0, pipe(descriptors.data()));
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        close(descriptors[0]);
        RuntimeDb owner(MakeOptions());
        const char ready = owner.Initialize(getpid()) == RuntimeDbInitResult::kReady ? '1' : '0';
        if (write(descriptors[1], &ready, 1) != 1) {
            _exit(1);
        }
        close(descriptors[1]);
        for (;;) {
            pause();
        }
    }
    close(descriptors[1]);
    pollfd notification{descriptors[0], POLLIN, 0};
    const int notified = poll(&notification, 1, 3000);
    char ready = '0';
    if (notified > 0) {
        EXPECT_EQ(1, read(descriptors[0], &ready, 1));
    }
    close(descriptors[0]);
    EXPECT_EQ('1', ready);
    RuntimeDb contender(MakeOptions());
    if (ready == '1') {
        EXPECT_EQ(RuntimeDbInitResult::kOwnerConflict, contender.Initialize(getpid()));
    }
    EXPECT_EQ(0, kill(child, SIGKILL));
    int status = 0;
    EXPECT_EQ(child, waitpid(child, &status, 0));
    EXPECT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(RuntimeDbInitResult::kReady, contender.Initialize(getpid()));
}

TEST_F(RuntimeDbTest, RestartRemovesStaleProjection)
{
    {
        RuntimeDb first(MakeOptions());
        ASSERT_EQ(RuntimeDbInitResult::kReady, first.Initialize(getpid()));
        ASSERT_TRUE(first.ReconcileNodes({MakeWorker("worker-old", 1, {MakePlugin(1)}, true)}));
        ASSERT_TRUE(first.SetReady(true));
        ASSERT_TRUE(first.ReconcileNodes({MakeWorker("worker-a", 1, {MakePlugin(7)}, true)}));
    }

    RuntimeDb second(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, second.Initialize(getpid()));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM worker_runtime"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime"));
}

TEST_F(RuntimeDbTest, ConcurrentProjectionsRemainWholeTransactions)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));

    std::atomic<bool> allSucceeded{true};
    std::vector<std::thread> threads;
    for (std::int64_t id = 1; id <= 8; ++id) {
        threads.emplace_back([&, id]() {
            if (!db.ReconcileNodes({MakeWorker("worker-a", static_cast<std::uint64_t>(id + 1), {MakePlugin(id)}, true)}
                )) {
                allSucceeded.store(false, std::memory_order_release);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_TRUE(allSucceeded.load(std::memory_order_acquire));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    const auto sequence =
        reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'");
    EXPECT_GE(sequence, 2);
    EXPECT_LE(sequence, 9);
    EXPECT_EQ(
        "test.model." + std::to_string(sequence - 1),
        reader.Text("SELECT plugin_id FROM plugin_runtime WHERE worker_endpoint='worker-a'")
    );
}

TEST_F(RuntimeDbTest, TransientWriteContentionDoesNotPermanentlyDegrade)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));

    // 外部连接持写锁超过 busy_timeout：本次投影返回失败，但 BUSY 属瞬态争用
    // （WAL 下读写互不阻塞，仅外部写方可能造成），不得永久降级投影模块
    sqlite3* blocker = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &blocker));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(blocker, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr));

    EXPECT_FALSE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));
    EXPECT_TRUE(db.IsAvailable());

    sqlite3_exec(blocker, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(blocker);

    // 锁释放后同一实例恢复投影
    EXPECT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));
    EXPECT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 2)}));
}

TEST_F(RuntimeDbTest, OpenFailureAndOperationsAfterCloseAreSafe)
{
    const auto parentFile = std::filesystem::temp_directory_path() / ("dcp_runtime_parent_" + std::to_string(getpid()));
    {
        std::ofstream output(parentFile);
        output << "not a directory";
    }

    RuntimeDbOptions invalid;
    invalid.dbPath = parentFile / "runtime.db";
    RuntimeDb failed(std::move(invalid));
    EXPECT_EQ(RuntimeDbInitResult::kProjectionUnavailable, failed.Initialize(getpid()));
    EXPECT_FALSE(failed.IsAvailable());

    RuntimeDb db(MakeOptions());
    ASSERT_EQ(RuntimeDbInitResult::kReady, db.Initialize(getpid()));
    db.Close();
    EXPECT_FALSE(db.SetReady(false));
    EXPECT_FALSE(db.ReconcileNodes({MakeWorker("worker-a", 1)}));
    EXPECT_FALSE(db.ReconcileNodes({MakeWorker("worker-a", 2, {MakePlugin(1)}, true)}));
    EXPECT_FALSE(db.ReconcileNodes({MakeWorker("worker-a", 2)}));

    std::filesystem::remove(parentFile);
}

TEST_F(RuntimeDbTest, DescriptorProfilesRemainIndependentAndRetainFullReleaseAndOperation)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    PluginAdvertisement first;
    first.publishedLimits = test::kTestPublishedLimits;
    first.contract.release.pluginId = "test.echo";
    first.displayName = "字节计算";
    first.contract.release.version = "1.0";
    first.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kProtobuf}};
    first.publishedLimits.maxInputBytes = 16;
    first.publishedLimits.maxResultBytes = 4096;
    auto second = first;
    second.publishedLimits.maxInputBytes = 1024;
    second.publishedLimits.maxResultBytes = 16;
    auto snapshot = MakeWorker("worker-a", 1, {first, second}, true);
    snapshot.session.instanceId = "worker-instance-a";
    const auto firstInstance = snapshot.Instances()[0].instanceId;
    const auto secondInstance = snapshot.Instances()[1].instanceId;
    ASSERT_TRUE(db.ReconcileNodes({snapshot}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Text("SELECT worker_instance_id FROM worker_runtime"), "worker-instance-a");
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 2);
    EXPECT_EQ(
        reader.Text("SELECT plugin_id FROM plugin_runtime WHERE plugin_instance_id='" + firstInstance + "'"),
        "test.echo"
    );
    EXPECT_EQ(
        reader.Text("SELECT version FROM plugin_runtime WHERE plugin_instance_id='" + firstInstance + "'"), "1.0"
    );
    EXPECT_EQ(
        reader.Int64("SELECT count(*) FROM pragma_table_info('plugin_runtime') WHERE name IN "
                     "('source','adapter','package_digest')"),
        0
    );

    EXPECT_EQ(
        reader.Int64(
            "SELECT published_max_input_bytes FROM plugin_runtime WHERE plugin_instance_id='" + firstInstance + "'"
        ),
        16
    );
    EXPECT_EQ(
        reader.Int64(
            "SELECT published_max_result_bytes FROM plugin_runtime WHERE plugin_instance_id='" + secondInstance + "'"
        ),
        16
    );
    EXPECT_EQ(reader.Text("SELECT input_encoding FROM operation_runtime LIMIT 1"), "json");
    EXPECT_EQ(reader.Text("SELECT output_encoding FROM operation_runtime LIMIT 1"), "protobuf");
    EXPECT_EQ(
        reader.Int64("SELECT COUNT(*) FROM pragma_table_info('plugin_runtime') "
                     "WHERE name IN ('operations_json','enabled_operations_json')"),
        0
    );
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 2);
    ASSERT_TRUE(db.ReconcileNodes({{{"worker-a", "worker-instance-a"}, 2, {}, false}}));
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 0);
    EXPECT_EQ(reader.Text("SELECT status FROM worker_runtime"), "OFFLINE");
}

TEST_F(RuntimeDbTest, FailedDescriptorWriteRollsBackWorkerAndEntireProfileSnapshot)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    PluginAdvertisement valid;
    valid.publishedLimits = test::kTestPublishedLimits;
    valid.contract.release.pluginId = "test.echo";
    valid.displayName = "原数据";
    valid.contract.release.version = "1.0";
    valid.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    auto original = MakeWorker("worker-a", 1, {valid}, true);
    original.session.instanceId = "original-instance";
    ASSERT_TRUE(db.ReconcileNodes({original}));
    sqlite3* rawDatabase = nullptr;
    ASSERT_EQ(sqlite3_open(m_dbPath.c_str(), &rawDatabase), SQLITE_OK);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(rawDatabase, &sqlite3_close);
    ASSERT_EQ(
        sqlite3_exec(
            writer.get(),
            "CREATE TRIGGER reject_profile BEFORE INSERT ON plugin_runtime "
            "WHEN NEW.display_name='模拟写入失败' BEGIN SELECT RAISE(ABORT,'模拟写入失败'); END;",
            nullptr, nullptr, nullptr
        ),
        SQLITE_OK
    );
    auto invalid = valid;
    invalid.displayName = "模拟写入失败";
    auto replacement = MakeWorker("worker-a", 2, {valid, invalid}, true);
    replacement.session.instanceId = "replacement-instance";
    EXPECT_FALSE(db.ReconcileNodes({replacement}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT projection_sequence FROM worker_runtime"), 1);
    EXPECT_EQ(reader.Text("SELECT worker_instance_id FROM worker_runtime"), "original-instance");
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
    EXPECT_EQ(reader.Text("SELECT display_name FROM plugin_runtime"), "原数据");
}

TEST_F(RuntimeDbTest, OperationFailureRollsBackAndNextSnapshotCommits)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    auto original = MakeWorker("worker-a", 1, {MakePlugin(1)}, true);
    ASSERT_TRUE(db.ReconcileNodes({original}));
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(m_dbPath.c_str(), &raw), SQLITE_OK);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, &sqlite3_close);
    ASSERT_EQ(
        sqlite3_exec(
            raw,
            "CREATE TRIGGER reject_operation BEFORE INSERT ON operation_runtime "
            "WHEN NEW.operation='reject-operation' BEGIN SELECT RAISE(ABORT,'拒绝操作行'); END;",
            nullptr, nullptr, nullptr
        ),
        SQLITE_OK
    );
    auto invalid = MakePlugin(2);
    invalid.contract.operations.front().name = "reject-operation";
    const auto replacement = MakeWorker("worker-a", 2, {MakePlugin(3), invalid}, true);
    // 操作行失败发生于节点、前一个插件和当前插件行之后，仍须回滚整个快照。
    EXPECT_FALSE(db.ReconcileNodes({replacement}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT projection_sequence FROM worker_runtime"), 1);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
    EXPECT_EQ(reader.Text("SELECT plugin_id FROM plugin_runtime"), "test.model.1");
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 3, {MakePlugin(4)}, true)}));
    EXPECT_EQ(reader.Int64("SELECT projection_sequence FROM worker_runtime"), 3);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
    EXPECT_EQ(reader.Text("SELECT plugin_id FROM plugin_runtime"), "test.model.4");
}

TEST_F(RuntimeDbTest, InvalidEncodingRollsBackEntireProjection)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    auto valid = MakePlugin(1);
    valid.contract.operations[0].inputEncoding = PayloadEncoding::kJson;
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker-a", 1, {valid}, true)}));
    constexpr std::underlying_type_t<PayloadEncoding> kUnknownEncodingValue = 100;
    // 故意注入底层整数可表示的未知编码，验证整批投影回滚。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownEncoding = static_cast<PayloadEncoding>(kUnknownEncodingValue);
    for (const auto encoding : {PayloadEncoding::kUnspecified, unknownEncoding}) {
        auto invalid = valid;
        invalid.contract.operations[0].inputEncoding = encoding;
        EXPECT_FALSE(db.ReconcileNodes({MakeWorker("worker-a", 2, {invalid}, true)}));
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ(reader.Int64("SELECT projection_sequence FROM worker_runtime"), 1);
        EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
        EXPECT_EQ(reader.Text("SELECT input_encoding FROM operation_runtime"), "json");
    }
}

TEST_F(RuntimeDbTest, LocalAndClusterScopesShareOneAtomicFreshSnapshot)
{
    RuntimeDb db(MakeOptions());
    const auto identity = GenerateUuidV4();
    ASSERT_EQ(db.Initialize(getpid(), {identity, "combined", "local-node", 789}), RuntimeDbInitResult::kReady);
    ASSERT_TRUE(db.SetReady(true));
    auto local = MakeWorker("local-node", 1, {MakePlugin(1)}, true, [](auto& instances) {
        instances.front().processId = 123;
        instances.front().processStartTicks = 456;
    });
    local.session.instanceId = identity;
    ASSERT_TRUE(db.ReconcileNodes({local}, local));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM plugin_runtime"));
    EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM operation_runtime"));
    EXPECT_EQ(identity, reader.Text("SELECT owner_instance_id FROM runtime_meta"));
    EXPECT_EQ(789, reader.Int64("SELECT owner_start_ticks FROM runtime_meta"));
    EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE process_id=123 AND process_start_ticks=456"));
    EXPECT_EQ("combined", reader.Text("SELECT role FROM runtime_meta"));
    EXPECT_EQ(1, reader.Int64("SELECT ready FROM runtime_meta"));
    EXPECT_EQ(1, reader.Int64("SELECT snapshot_sequence FROM runtime_meta"));
    EXPECT_GT(reader.Int64("SELECT committed_monotonic_ms FROM runtime_meta"), 0);
    ASSERT_TRUE(db.ReconcileNodes({}, local));
    EXPECT_EQ(2, reader.Int64("SELECT snapshot_sequence FROM runtime_meta"));
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE scope='local'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE scope='cluster'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM pragma_foreign_key_check"));
    auto duplicated = local.Instances();
    duplicated.push_back(duplicated.front());
    NodeSnapshot invalid{local.session, local.sequence, std::move(duplicated), local.online};
    EXPECT_FALSE(db.ReconcileNodes({invalid}, local));
    EXPECT_EQ(2, reader.Int64("SELECT snapshot_sequence FROM runtime_meta"));
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE scope='local'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE scope='cluster'"));
    ASSERT_TRUE(db.ReconcileNodes({local}, local));
    EXPECT_EQ(3, reader.Int64("SELECT snapshot_sequence FROM runtime_meta"));
}

TEST_F(RuntimeDbTest, RefreshOnlyTouchesMetadataAndRequiresCommittedSnapshot)
{
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    EXPECT_FALSE(db.RefreshSnapshot());
    ASSERT_TRUE(db.ReconcileNodes({MakeWorker("worker", 1, {MakePlugin(1)}, true)}));
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(m_dbPath.c_str(), &raw), SQLITE_OK);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, &sqlite3_close);
    ASSERT_EQ(
        sqlite3_exec(
            writer.get(),
            "CREATE TRIGGER reject_rewrite BEFORE DELETE ON plugin_runtime BEGIN SELECT RAISE(ABORT,'不应重写'); END;",
            nullptr, nullptr, nullptr
        ),
        SQLITE_OK
    );
    ASSERT_TRUE(db.SetReady(true));
    ASSERT_TRUE(db.RefreshSnapshot());
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT snapshot_sequence FROM runtime_meta"), 2);
    EXPECT_EQ(reader.Int64("SELECT ready FROM runtime_meta"), 1);
    EXPECT_EQ(reader.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
    ASSERT_TRUE(db.SetReady(false));
    ASSERT_TRUE(db.RefreshSnapshot());
    EXPECT_EQ(reader.Int64("SELECT ready FROM runtime_meta"), 0);
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    EXPECT_FALSE(db.RefreshSnapshot());
}

TEST_F(RuntimeDbTest, ProjectionComparesContentAndDropsBaselineAfterSamplingFailureOrRebuild)
{
    using namespace std::chrono_literals;
    RuntimeDb db(MakeOptions());
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    std::mutex sourceMutex;
    auto source = MakeWorker("local", 1, {MakePlugin(1)}, true);
    bool fail = false;
    NodeProjection projection(
        [&] {
            std::lock_guard<std::mutex> lock(sourceMutex);
            if (fail) {
                throw std::runtime_error("模拟采样失败");
            }
            return RuntimeSnapshot{{}, source};
        },
        db
    );
    projection.Start();
    ASSERT_TRUE(projection.Wait(2s));
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(m_dbPath.c_str(), &raw), SQLITE_OK);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, &sqlite3_close);
    ASSERT_EQ(
        sqlite3_exec(
            writer.get(),
            "CREATE TABLE rewrite_count(value INTEGER); INSERT INTO rewrite_count VALUES(0);"
            "CREATE TRIGGER count_rewrite AFTER DELETE ON plugin_runtime BEGIN UPDATE rewrite_count SET value=value+1; "
            "END;",
            nullptr, nullptr, nullptr
        ),
        SQLITE_OK
    );
    projection.Changed();
    ASSERT_TRUE(projection.Wait(2s));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(reader.Int64("SELECT value FROM rewrite_count"), 0);
    {
        std::lock_guard<std::mutex> lock(sourceMutex);
        auto instances = source.Instances();
        instances.front().instanceName = "内容已变但序号不变";
        source.instanceSnapshot =
            std::make_shared<const std::vector<PluginInstanceAdvertisement>>(std::move(instances));
    }
    projection.Changed();
    ASSERT_TRUE(projection.Wait(2s));
    EXPECT_EQ(reader.Text("SELECT instance_name FROM plugin_runtime"), "内容已变但序号不变");
    EXPECT_GT(reader.Int64("SELECT value FROM rewrite_count"), 0);
    {
        std::lock_guard<std::mutex> lock(sourceMutex);
        fail = true;
    }
    projection.Changed();
    EXPECT_FALSE(projection.Wait(150ms));
    const auto sequence = reader.Int64("SELECT snapshot_sequence FROM runtime_meta");
    EXPECT_FALSE(projection.Wait(150ms));
    EXPECT_EQ(reader.Int64("SELECT snapshot_sequence FROM runtime_meta"), sequence);
    const auto rewrites = reader.Int64("SELECT value FROM rewrite_count");
    {
        std::lock_guard<std::mutex> lock(sourceMutex);
        fail = false;
    }
    projection.Changed();
    ASSERT_TRUE(projection.Wait(2s));
    EXPECT_GT(reader.Int64("SELECT value FROM rewrite_count"), rewrites);
    ASSERT_EQ(db.Initialize(getpid()), RuntimeDbInitResult::kReady);
    projection.Changed();
    ASSERT_TRUE(projection.Wait(2s));
    ReadOnlyDb rebuilt(m_dbPath);
    EXPECT_EQ(rebuilt.Int64("SELECT COUNT(*) FROM plugin_runtime"), 1);
    projection.Stop();
}

}  // namespace
}  // namespace dcp
