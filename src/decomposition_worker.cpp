#include "decomposition_worker.hpp"

#include "csgify/worker.hpp"
#include "occt_boolean.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <vector>

#include <BOPAlgo_Splitter.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>

namespace csgify::detail {
namespace {

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        const auto base = std::filesystem::temp_directory_path() / "csgify-boolean-XXXXXX";
        std::string name = base.string();
        if (const char* directory = ::mkdtemp(name.data())) path = directory;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        if (!path.empty()) std::filesystem::remove_all(path, error);
    }
    std::filesystem::path path;
};

TopoDS_Shape read_shape(const std::filesystem::path& path) {
    BRep_Builder builder;
    TopoDS_Shape shape;
    if (!BRepTools::Read(shape, path.c_str(), builder)) return {};
    return shape;
}

template <class Operation>
TopoDS_Shape binary_result(const TopoDS_Shape& argument, const TopoDS_Shape& tool,
                            double fuzzy) {
    Operation operation;
    build_binary_boolean(operation, argument, tool, fuzzy);
    return operation.IsDone() && !operation.HasErrors()
        ? operation.Shape() : TopoDS_Shape{};
}

} // namespace

thread_local DecompositionDeadline* DecompositionDeadline::current_ = nullptr;

DecompositionDeadline::DecompositionDeadline(const std::string& executable,
        std::uint64_t milliseconds, std::chrono::steady_clock::duration& elapsed,
        bool& timed_out)
    : previous_(current_), executable_(executable),
      started_(std::chrono::steady_clock::now()), elapsed_(elapsed),
      timed_out_(timed_out) {
    using Clock = std::chrono::steady_clock;
    const auto representable = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::time_point::max() - started_).count();
    const auto limit = std::chrono::milliseconds(
        std::min<std::uint64_t>(milliseconds, representable));
    const auto remaining = std::chrono::duration_cast<Clock::duration>(limit) - elapsed_;
    deadline_ = started_ + std::max(Clock::duration::zero(), remaining);
    if (milliseconds > 0 && !executable.empty()) current_ = this;
}

DecompositionDeadline::~DecompositionDeadline() {
    if (current_ == this) elapsed_ += std::chrono::steady_clock::now() - started_;
    current_ = previous_;
}

bool DecompositionDeadline::enabled() {
    return current_ != nullptr;
}

bool DecompositionDeadline::expired() {
    if (current_ == this && std::chrono::steady_clock::now() >= deadline_)
        timed_out_ = true;
    return timed_out_;
}

TopoDS_Shape DecompositionDeadline::execute(const char* operation,
        const TopoDS_Shape& argument, const NCollection_List<TopoDS_Shape>& tools,
        double fuzzy) {
    auto& scope = *current_;
    const auto remaining_ms = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            scope.deadline_ - std::chrono::steady_clock::now()).count();
    };
    if (scope.timed_out_ || remaining_ms() <= 0) {
        scope.timed_out_ = true;
        return {};
    }
    try {
        TemporaryDirectory workspace;
        if (workspace.path.empty()) return {};
        const auto input = workspace.path / "operands.brep";
        const auto output = workspace.path / "result.brep";
        TopoDS_Compound operands;
        BRep_Builder builder;
        builder.MakeCompound(operands);
        builder.Add(operands, argument);
        for (const auto& tool : tools) builder.Add(operands, tool);
        if (!BRepTools::Write(operands, input.c_str())) return {};
        std::ostringstream tolerance;
        tolerance.imbue(std::locale::classic());
        tolerance << std::setprecision(std::numeric_limits<double>::max_digits10) << fuzzy;
        const auto remaining = remaining_ms();
        if (remaining <= 0) {
            scope.timed_out_ = true;
            return {};
        }
        ProcessLimits limits;
        limits.wall_time_ms = static_cast<std::uint64_t>(remaining);
        const auto result = run_bounded_process(
            {scope.executable_, "_decomposition-worker", operation,
             input.string(), output.string(), tolerance.str()}, limits);
        scope.timed_out_ = result.timed_out;
        return result.success ? read_shape(output) : TopoDS_Shape{};
    } catch (const std::filesystem::filesystem_error&) {
        return {};
    } catch (const Standard_Failure&) {
        return {};
    }
}

int run_decomposition_worker(int argc, char** argv) {
    if (argc != 6) return 1;
    try {
        const std::string operation = argv[2];
        const auto operands = read_shape(argv[3]);
        if (operands.IsNull()) return 1;
        std::istringstream tolerance(argv[5]);
        tolerance.imbue(std::locale::classic());
        double fuzzy = 0;
        if (!(tolerance >> fuzzy)) return 1;
        TopoDS_Iterator it(operands);
        if (!it.More()) return 1;
        const TopoDS_Shape argument = it.Value();
        it.Next();
        if (!it.More()) return 1;
        TopoDS_Shape result;
        if (operation == "split") {
            NCollection_List<TopoDS_Shape> arguments, tools;
            arguments.Append(argument);
            for (; it.More(); it.Next()) tools.Append(it.Value());
            BOPAlgo_Splitter splitter;
            splitter.SetArguments(arguments);
            splitter.SetTools(tools);
            splitter.SetNonDestructive(true);
            splitter.SetFuzzyValue(fuzzy);
            splitter.Perform();
            if (!splitter.HasErrors()) result = splitter.Shape();
        } else if (operation == "cut") {
            result = binary_result<BRepAlgoAPI_Cut>(argument, it.Value(), fuzzy);
        } else if (operation == "common") {
            result = binary_result<BRepAlgoAPI_Common>(argument, it.Value(), fuzzy);
        } else if (operation == "fuse") {
            result = binary_result<BRepAlgoAPI_Fuse>(argument, it.Value(), fuzzy);
        }
        return result.IsNull() || !BRepTools::Write(result, argv[4]) ? 1 : 0;
    } catch (const Standard_Failure&) {
        return 1;
    }
}

} // namespace csgify::detail
