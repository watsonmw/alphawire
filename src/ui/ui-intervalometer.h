#pragma once

#include <chrono>
#include <string>

struct Intervalometer {
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::milliseconds;
    Milliseconds delay{0};
    Milliseconds interval{5000};
    int count = 10;
    Milliseconds duration{60000};
    bool byDuration = false;
    bool running = false;
    long long shots = 0;
    Clock::time_point next, end;

    bool Valid() const {
        return delay.count() >= 0 && interval.count() > 0 && (byDuration ? duration.count() : count) > 0;
    }

    long long PlannedShots() const {
        return byDuration ? 1 + (duration - Milliseconds{1}) / interval : count;
    }

    static std::string SecondsJson(Milliseconds time) {
        auto seconds = std::to_string(time.count() / 1000);
        auto fraction = time.count() % 1000;
        if (fraction) {
            seconds += "." + std::to_string(1000 + fraction).substr(1);
        }
        return seconds;
    }

    std::string SettingsJson() const {
        std::string json = "{\n";
        json += "  \"delay_seconds\": " + SecondsJson(delay) + ",\n";
        json += "  \"interval_seconds\": " + SecondsJson(interval) + ",\n";
        if (byDuration) {
            json += "  \"mode\": \"duration\",\n";
            json += "  \"duration_seconds\": " + SecondsJson(duration) + ",\n";
        } else {
            json += "  \"mode\": \"count\",\n";
        }
        json += "  \"planned_shots\": " + std::to_string(PlannedShots()) + "\n}\n";
        return json;
    }

    int FilenameDigits() const {
        auto planned = PlannedShots();
        int digits = 4;
        while (planned >= 10000) {
            planned /= 10;
            ++digits;
        }
        return digits;
    }

    void Start(Clock::time_point now) {
        running = Valid();
        shots = 0;
        next = now + delay;
        end = next + duration;
    }

    bool Tick(Clock::time_point now, bool ready) {
        if (!running) {
            return false;
        }
        if (byDuration && now >= end) {
            running = false;
            return false;
        }
        if (now < next) {
            return false;
        }
        // Stay on the original cadence without replaying missed shots.
        next += interval * ((now - next) / interval + 1);
        if (!ready) {
            return false;
        }
        ++shots;
        if (!byDuration && shots >= count) {
            running = false;
        }
        return true;
    }
};
