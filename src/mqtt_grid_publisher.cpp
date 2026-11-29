#include "mqtt_grid_publisher.hpp"

#include <mosquitto.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>

namespace
{
using Clock = std::chrono::steady_clock;

std::string trim(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

int integer(const std::string& value)
{
    std::size_t parsed = 0;
    const int result = std::stoi(value, &parsed);
    if (parsed != value.size())
        throw std::invalid_argument("ongeldig geheel getal");
    return result;
}

bool boolean(const std::string& value)
{
    if (value == "true") return true;
    if (value == "false") return false;
    throw std::invalid_argument("verwacht true of false");
}

std::string timestamp_now()
{
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);
    std::ostringstream result;
    result << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return result.str();
}

void optional_number(std::ostream& out, const std::optional<double>& value)
{
    if (value && std::isfinite(*value))
        out << *value;
    else
        out << "null";
}

struct ClientState
{
    bool connected = false;
    bool in_flight = false;
};

void on_connect(mosquitto*, void* context, int result)
{
    auto& state = *static_cast<ClientState*>(context);
    state.connected = result == 0;
    if (result == 0)
        std::cerr << "MQTT verbonden\n";
    else
        std::cerr << "MQTT verbinding geweigerd: " << mosquitto_connack_string(result) << '\n';
}

void on_disconnect(mosquitto*, void* context, int result)
{
    auto& state = *static_cast<ClientState*>(context);
    state.connected = false;
    std::cerr << "MQTT verbinding verbroken: " << mosquitto_strerror(result) << '\n';
}

void on_publish(mosquitto*, void* context, int)
{
    static_cast<ClientState*>(context)->in_flight = false;
}
}

MqttConfig load_mqtt_config(const std::string& path, bool required)
{
    MqttConfig config;
    std::ifstream input(path);
    if (!input)
    {
        if (required)
            throw std::runtime_error("MQTT-configuratie niet leesbaar: " + path);
        struct stat info{};
        if (stat(path.c_str(), &info) == 0 || errno != ENOENT)
            throw std::runtime_error("MQTT-configuratie niet leesbaar: " + path);
        return config;
    }

    std::string line;
    unsigned line_number = 0;
    while (std::getline(input, line))
    {
        ++line_number;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos)
            throw std::runtime_error("ongeldige MQTT-configuratieregel " + std::to_string(line_number));
        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        try
        {
            if (key == "mqtt.enabled") config.enabled = boolean(value);
            else if (key == "mqtt.host") config.host = value;
            else if (key == "mqtt.port") config.port = integer(value);
            else if (key == "mqtt.username") config.username = value;
            else if (key == "mqtt.password_file") config.password_file = value;
            else if (key == "mqtt.client_id") config.client_id = value;
            else if (key == "mqtt.base_topic") config.base_topic = value;
            else if (key == "mqtt.qos") config.qos = integer(value);
            else if (key == "mqtt.retain") config.retain = boolean(value);
            else if (key == "mqtt.publish_interval_ms") config.publish_interval_ms = integer(value);
            else if (key == "mqtt.stale_timeout_ms") config.stale_timeout_ms = integer(value);
            else throw std::invalid_argument("onbekende instelling");
        }
        catch (const std::exception&)
        {
            throw std::runtime_error("ongeldige MQTT-configuratieregel " + std::to_string(line_number));
        }
    }
    if (!input.eof())
        throw std::runtime_error("fout bij lezen MQTT-configuratie");
    if (config.enabled && (config.host.empty() || config.client_id.empty() ||
        config.base_topic.empty() || config.base_topic.back() == '/' ||
        config.base_topic.find_first_of("+#") != std::string::npos ||
        config.port < 1 || config.port > 65535 || config.qos < 0 || config.qos > 2 ||
        config.retain || config.publish_interval_ms < 1 || config.stale_timeout_ms < 1))
        throw std::runtime_error("ongeldige MQTT-instellingen (state retain moet false zijn)");
    return config;
}

std::optional<GridSnapshot> make_grid_snapshot(const GridReading& reading,
                                              std::uint64_t sequence,
                                              const std::string& timestamp)
{
    GridSnapshot snapshot{timestamp, sequence, {}, reading};
    double total = 0;
    for (std::size_t i = 0; i < snapshot.power_w.size(); ++i)
    {
        const auto& phase = reading.phases[i];
        if (!phase.consumption_kw || !phase.injection_kw ||
            !std::isfinite(*phase.consumption_kw) || !std::isfinite(*phase.injection_kw) ||
            *phase.consumption_kw < 0 || *phase.injection_kw < 0)
            return std::nullopt;
        snapshot.power_w[i] = (*phase.consumption_kw - *phase.injection_kw) * 1000.0;
        total += snapshot.power_w[i];
        if (!std::isfinite(snapshot.power_w[i]) || !std::isfinite(total))
            return std::nullopt;
    }
    return snapshot;
}

std::string grid_snapshot_json(const GridSnapshot& snapshot)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    const double total = snapshot.power_w[0] + snapshot.power_w[1] + snapshot.power_w[2];
    out << "{\"timestamp\":\"" << snapshot.timestamp << "\",\"sequence\":" << snapshot.sequence
        << ",\"valid\":true,\"phase_count\":3,\"power_w\":" << total
        << ",\"frequency_hz\":null,\"energy_import_kwh\":";
    optional_number(out, snapshot.reading.energy_import_kwh);
    out << ",\"energy_export_kwh\":";
    optional_number(out, snapshot.reading.energy_export_kwh);
    for (std::size_t i = 0; i < snapshot.power_w.size(); ++i)
    {
        out << ",\"l" << i + 1 << "\":{\"power_w\":" << snapshot.power_w[i]
            << ",\"voltage_v\":";
        optional_number(out, snapshot.reading.phases[i].voltage_v);
        out << ",\"current_a\":";
        optional_number(out, snapshot.reading.phases[i].current_a);
        out << '}';
    }
    return out.str() + '}';
}

bool grid_data_stale(Clock::time_point last, Clock::time_point now,
                     std::chrono::milliseconds timeout)
{
    return last == Clock::time_point{} || now - last > timeout;
}

MqttGridPublisher::MqttGridPublisher(MqttConfig config) : config_(std::move(config))
{
    struct stat info{};
    if (stat(config_.password_file.c_str(), &info) != 0)
        throw std::runtime_error("MQTT-wachtwoordbestand niet toegankelijk");
    if ((info.st_mode & (S_IRWXG | S_IRWXO)) != 0)
        std::cerr << "waarschuwing: MQTT-wachtwoordbestand is toegankelijk voor groep/anderen\n";
    std::ifstream input(config_.password_file);
    if (!input || !std::getline(input, password_))
        throw std::runtime_error("MQTT-wachtwoordbestand niet leesbaar");
    if (!password_.empty() && password_.back() == '\r')
        password_.pop_back();
    if (password_.empty())
        throw std::runtime_error("MQTT-wachtwoordbestand is leeg");
    const int result = mosquitto_lib_init();
    if (result != MOSQ_ERR_SUCCESS)
        throw std::runtime_error("mosquitto initialiseren mislukt");
    try
    {
        worker_ = std::thread(&MqttGridPublisher::run, this);
    }
    catch (...)
    {
        mosquitto_lib_cleanup();
        throw;
    }
}

MqttGridPublisher::~MqttGridPublisher()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    worker_.join();
    mosquitto_lib_cleanup();
}

void MqttGridPublisher::submit(const GridReading& reading)
{
    const auto now = Clock::now();
    bool recovered = false;
    {
        std::lock_guard lock(mutex_);
        auto snapshot = make_grid_snapshot(reading, sequence_ + 1, timestamp_now());
        if (!snapshot)
            return;
        ++sequence_;
        latest_ = std::move(snapshot);
        last_valid_ = now;
        recovered = stale_logged_;
        stale_logged_ = false;
    }
    if (recovered)
        std::cerr << "P1-data hersteld\n";
    wake_.notify_one();
}

void MqttGridPublisher::poll()
{
    bool report = false;
    {
        std::lock_guard lock(mutex_);
        const auto last = last_valid_ == Clock::time_point{} ? started_ : last_valid_;
        if (!stale_logged_ && grid_data_stale(last, Clock::now(),
                std::chrono::milliseconds(config_.stale_timeout_ms)))
        {
            stale_logged_ = true;
            report = true;
        }
    }
    if (report)
        std::cerr << "waarschuwing: P1-data verouderd of onvolledig\n";
}

void MqttGridPublisher::run()
{
    const std::string status_topic = config_.base_topic + "/status";
    const std::string state_topic = config_.base_topic + "/state";
    const std::string offline = "{\"online\":false}";
    unsigned backoff = 1;
    bool previously_stale = true;
    std::uint64_t published_sequence = 0;
    auto last_state_publish = Clock::time_point{};
    while (true)
    {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) break;
        }
        ClientState state;
        mosquitto* client = mosquitto_new(config_.client_id.c_str(), true, &state);
        if (!client)
        {
            std::cerr << "MQTT client aanmaken mislukt\n";
        }
        else
        {
            mosquitto_connect_callback_set(client, on_connect);
            mosquitto_disconnect_callback_set(client, on_disconnect);
            mosquitto_publish_callback_set(client, on_publish);
            int rc = mosquitto_username_pw_set(client, config_.username.c_str(), password_.c_str());
            if (rc == MOSQ_ERR_SUCCESS)
                rc = mosquitto_will_set(client, status_topic.c_str(), static_cast<int>(offline.size()),
                                        offline.data(), config_.qos, true);
            if (rc == MOSQ_ERR_SUCCESS)
                rc = mosquitto_connect(client, config_.host.c_str(), config_.port, 10);
            if (rc != MOSQ_ERR_SUCCESS)
                std::cerr << "MQTT verbinding mislukt: " << mosquitto_strerror(rc) << '\n';
            bool status_dirty = true;
            bool was_connected = false;
            bool shutdown = false;
            while (rc == MOSQ_ERR_SUCCESS)
            {
                rc = mosquitto_loop(client, 100, 1);
                if (rc != MOSQ_ERR_SUCCESS) break;
                std::optional<GridSnapshot> latest;
                Clock::time_point last_valid;
                {
                    std::lock_guard lock(mutex_);
                    shutdown = stopping_;
                    latest = latest_;
                    last_valid = last_valid_;
                }
                const auto now = Clock::now();
                const bool stale = grid_data_stale(last_valid, now,
                    std::chrono::milliseconds(config_.stale_timeout_ms));
                if (stale != previously_stale)
                {
                    previously_stale = stale;
                    status_dirty = true;
                }
                if (state.connected && !was_connected)
                {
                    backoff = 1;
                    status_dirty = true;
                    was_connected = true;
                    published_sequence = 0;
                }
                if (shutdown)
                    break;
                if (!state.connected || state.in_flight)
                    continue;

                std::string payload;
                const char* topic = nullptr;
                bool retain = false;
                if (status_dirty)
                {
                    payload = "{\"online\":true,\"valid_p1\":" +
                        std::string(stale ? "false" : "true") +
                        ",\"version\":\"development\",\"timestamp\":\"" + timestamp_now() + "\"}";
                    topic = status_topic.c_str();
                    retain = true;
                }
                else if (!stale && latest && latest->sequence > published_sequence &&
                         now - last_state_publish >= std::chrono::milliseconds(config_.publish_interval_ms))
                {
                    payload = grid_snapshot_json(*latest);
                    topic = state_topic.c_str();
                }
                if (topic)
                {
                    state.in_flight = true;
                    rc = mosquitto_publish(client, nullptr, topic, static_cast<int>(payload.size()),
                                           payload.data(), config_.qos, retain);
                    if (rc != MOSQ_ERR_SUCCESS)
                    {
                        state.in_flight = false;
                        std::cerr << "MQTT publiceren mislukt: " << mosquitto_strerror(rc) << '\n';
                    }
                    else
                    {
                        if (retain) status_dirty = false;
                        else
                        {
                            published_sequence = latest->sequence;
                            last_state_publish = now;
                        }
                    }
                }
            }
            if (shutdown && state.connected)
            {
                // Closing the socket without DISCONNECT makes the broker publish the retained will.
                std::cerr << "MQTT wordt afgesloten; broker publiceert de offline-status\n";
            }
            if (rc != MOSQ_ERR_SUCCESS)
                std::cerr << "MQTT netwerkfout: " << mosquitto_strerror(rc) << '\n';
            mosquitto_destroy(client);
            if (shutdown) break;
        }
        std::unique_lock lock(mutex_);
        if (stopping_) break;
        std::cerr << "MQTT opnieuw verbinden over " << backoff << " s\n";
        wake_.wait_for(lock, std::chrono::seconds(backoff), [this] { return stopping_; });
        backoff = std::min(backoff * 2, 30U);
    }
}
