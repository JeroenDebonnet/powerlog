#pragma once

#include "p1_logger.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

struct MqttConfig
{
    bool enabled = false;
    std::string host = "127.0.0.1";
    int port = 1883;
    std::string username = "powerlog";
    std::string password_file = "/etc/powerlog/mqtt-password";
    std::string client_id = "powerlog-p1";
    std::string base_topic = "powerlog/grid";
    int qos = 0;
    bool retain = false;
    int publish_interval_ms = 1000;
    int stale_timeout_ms = 5000;
};

MqttConfig load_mqtt_config(const std::string& path, bool required);

struct GridSnapshot
{
    std::string timestamp;
    std::uint64_t sequence;
    std::array<double, 3> power_w;
    GridReading reading;
};

std::optional<GridSnapshot> make_grid_snapshot(const GridReading& reading,
                                              std::uint64_t sequence,
                                              const std::string& timestamp);
std::string grid_snapshot_json(const GridSnapshot& snapshot);
bool grid_data_stale(std::chrono::steady_clock::time_point last,
                     std::chrono::steady_clock::time_point now,
                     std::chrono::milliseconds timeout);

class MqttGridPublisher
{
public:
    explicit MqttGridPublisher(MqttConfig config);
    ~MqttGridPublisher();
    MqttGridPublisher(const MqttGridPublisher&) = delete;
    MqttGridPublisher& operator=(const MqttGridPublisher&) = delete;

    void submit(const GridReading& reading);
    void poll();

private:
    void run();

    MqttConfig config_;
    std::string password_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::uint64_t sequence_ = 0;
    std::optional<GridSnapshot> latest_;
    const std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last_valid_{};
    bool stale_logged_ = false;
    std::thread worker_;
};
