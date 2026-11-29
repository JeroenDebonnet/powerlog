#include "mqtt_grid_publisher.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <pty.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace
{
void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

GridReading reading(double a, double b, double c)
{
    GridReading result;
    const std::array<double, 3> watts{a, b, c};
    for (std::size_t i = 0; i < watts.size(); ++i)
    {
        result.phases[i].consumption_kw = std::max(watts[i], 0.0) / 1000;
        result.phases[i].injection_kw = std::max(-watts[i], 0.0) / 1000;
    }
    return result;
}

std::string telegram(const std::string& records)
{
    const std::string body = "/test\r\n" + records + "!";
    std::uint16_t crc = 0;
    for (unsigned char byte : body)
    {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    std::ostringstream result;
    result << body << std::uppercase << std::hex << std::setfill('0') << std::setw(4)
           << crc << "\r\n";
    return result.str();
}

void check_telegram_processing()
{
    int master = -1;
    int slave = -1;
    char name[256]{};
    check(openpty(&master, &slave, name, nullptr, nullptr) == 0, "openpty");
    char path[] = "/tmp/powerlog-grid-test-XXXXXX";
    check(mkdtemp(path) != nullptr, "mkdtemp");
    {
        P1Logger logger(name, path);
        unsigned count = 0;
        GridReading last;
        logger.set_grid_reading_callback([&](const GridReading& value) { ++count; last = value; });
        logger.run();
        const std::string records =
            "1-0:21.7.0(01.200*kW)\r\n1-0:22.7.0(00.000*kW)\r\n"
            "1-0:41.7.0(00.000*kW)\r\n1-0:42.7.0(00.700*kW)\r\n"
            "1-0:61.7.0(00.000*kW)\r\n1-0:62.7.0(00.450*kW)\r\n"
            "1-0:32.7.0(230.0*V)\r\n"
            "1-0:1.8.1(00100.000*kWh)\r\n1-0:1.8.2(00200.000*kWh)\r\n"
            "1-0:2.8.1(00010.000*kWh)\r\n1-0:2.8.2(00020.000*kWh)\r\n";
        const std::string valid = telegram(records);
        check(write(master, valid.data(), valid.size()) == static_cast<ssize_t>(valid.size()), "write");
        logger.run();
        check(count == 1, "CRC-valid telegram not processed");
        const auto snapshot = make_grid_snapshot(last, 1, "2026-01-01T00:00:00Z");
        check(snapshot && std::abs(snapshot->power_w[0] + snapshot->power_w[1] +
                                   snapshot->power_w[2] - 50) < 1e-8, "telegram total");
        check(last.energy_import_kwh && *last.energy_import_kwh == 300, "same-telegram import energy");
        check(last.energy_export_kwh && *last.energy_export_kwh == 30, "same-telegram export energy");
        std::string invalid = valid;
        invalid[invalid.size() - 3] = invalid[invalid.size() - 3] == '0' ? '1' : '0';
        check(write(master, invalid.data(), invalid.size()) == static_cast<ssize_t>(invalid.size()), "write bad CRC");
        logger.run();
        check(count == 1, "bad CRC must not publish");
        std::string wrong_unit_records = records;
        wrong_unit_records.replace(wrong_unit_records.find("*kW"), 3, "*W");
        const std::string wrong_unit = telegram(wrong_unit_records);
        check(write(master, wrong_unit.data(), wrong_unit.size()) == static_cast<ssize_t>(wrong_unit.size()), "write wrong unit");
        logger.run();
        check(count == 2 && !make_grid_snapshot(last, 2, "2026-01-01T00:00:01Z"),
              "wrong power unit must not create valid snapshot");
        const std::string missing = telegram("1-0:21.7.0(01.200*W)\r\n");
        check(write(master, missing.data(), missing.size()) == static_cast<ssize_t>(missing.size()), "write incomplete");
        logger.run();
        check(count == 3 && !make_grid_snapshot(last, 3, "2026-01-01T00:00:01Z"),
              "incomplete telegram must not create valid snapshot");
        check(!last.energy_import_kwh, "old energy must not carry over");
    }
    close(master);
    close(slave);
    std::filesystem::remove_all(path);
}
}

int main()
{
    try
    {
        const auto a = make_grid_snapshot(reading(1200, -700, -450), 1, "2026-01-01T00:00:00Z");
        check(a.has_value(), "valid import snapshot");
        check(std::abs(a->power_w[0] + a->power_w[1] + a->power_w[2] - 50) < 1e-8, "import sign");
        const auto b = make_grid_snapshot(reading(-500, -200, 100), 2, "2026-01-01T00:00:01Z");
        check(b.has_value(), "valid export snapshot");
        check(std::abs(b->power_w[0] + b->power_w[1] + b->power_w[2] + 600) < 1e-8, "export sign");
        const std::string json = grid_snapshot_json(*a);
        check(json == "{\"timestamp\":\"2026-01-01T00:00:00Z\",\"sequence\":1,"
                      "\"valid\":true,\"phase_count\":3,\"power_w\":50,"
                      "\"frequency_hz\":null,\"energy_import_kwh\":null,"
                      "\"energy_export_kwh\":null,"
                      "\"l1\":{\"power_w\":1200,\"voltage_v\":null,\"current_a\":null},"
                      "\"l2\":{\"power_w\":-700,\"voltage_v\":null,\"current_a\":null},"
                      "\"l3\":{\"power_w\":-450,\"voltage_v\":null,\"current_a\":null}}",
              "complete JSON serialization");
        check(json.find("\"sequence\":1") != std::string::npos, "JSON sequence");
        check(json.find("\"power_w\":50") != std::string::npos, "JSON power");
        check(json.find("\"voltage_v\":null") != std::string::npos, "JSON optional null");
        auto missing = reading(1, 2, 3);
        missing.phases[1].injection_kw.reset();
        check(!make_grid_snapshot(missing, 1, ""), "missing power");
        missing = reading(1, 2, 3);
        missing.phases[0].consumption_kw = std::numeric_limits<double>::quiet_NaN();
        check(!make_grid_snapshot(missing, 1, ""), "NaN power");
        missing.phases[0].consumption_kw = std::numeric_limits<double>::infinity();
        check(!make_grid_snapshot(missing, 1, ""), "infinite power");
        missing = reading(1, 2, 3);
        missing.phases[0].voltage_v = std::numeric_limits<double>::infinity();
        const auto optional = make_grid_snapshot(missing, 3, "2026-01-01T00:00:02Z");
        check(optional && grid_snapshot_json(*optional).find("\"voltage_v\":null") != std::string::npos,
              "non-finite optional value");
        const auto now = std::chrono::steady_clock::now();
        check(!grid_data_stale(now, now + std::chrono::milliseconds(5000), std::chrono::milliseconds(5000)), "timeout boundary");
        check(grid_data_stale(now, now + std::chrono::milliseconds(5001), std::chrono::milliseconds(5000)), "stale timeout");
        check_telegram_processing();
        std::cout << "grid tests geslaagd\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "grid test mislukt: " << error.what() << '\n';
        return 1;
    }
}
