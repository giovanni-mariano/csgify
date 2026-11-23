#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include <NCollection_List.hxx>
#include <TopoDS_Shape.hxx>

namespace csgify::detail {

// An opt-in deadline shared by all Boolean operations tried for this target.
// Scope remains on the coordinator thread. The worker is a separate CLI
// process so a timeout can terminate an unresponsive OCCT call.
class DecompositionDeadline {
public:
    DecompositionDeadline(const std::string& executable, std::uint64_t milliseconds,
                          std::chrono::steady_clock::duration& elapsed,
                          bool& timed_out);
    ~DecompositionDeadline();
    DecompositionDeadline(const DecompositionDeadline&) = delete;
    DecompositionDeadline& operator=(const DecompositionDeadline&) = delete;

    static bool enabled();
    bool expired();
    static TopoDS_Shape execute(const char* operation, const TopoDS_Shape& argument,
                                const NCollection_List<TopoDS_Shape>& tools,
                                double fuzzy_value = -1.0);

private:
    static thread_local DecompositionDeadline* current_;
    DecompositionDeadline* previous_;
    std::string executable_;
    std::chrono::steady_clock::time_point started_;
    std::chrono::steady_clock::time_point deadline_;
    std::chrono::steady_clock::duration& elapsed_;
    bool& timed_out_;
};

int run_decomposition_worker(int argc, char** argv);

} // namespace csgify::detail
