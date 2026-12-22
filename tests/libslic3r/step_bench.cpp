// Standalone STEP import benchmark for comparing OCCT builds.
//
// Usage:
//   step_bench [--output-dir DIR] [--runs N] [--warmup N]
//              [--deflection-linear X] [--deflection-angle Y] [--split 0|1]
//              FILE.step [FILE.step ...]
//
// Writes <output-dir>/result.json (schema "StepImportBench-v1") and prints one
// line per measured run plus the report path. Each measured run exercises:
//   - preview path: Step::load() followed by Step::get_triangle_num()
//   - full import:  load_step() including coarse stage timings via stepFn

#include "libslic3r/Model.hpp"
#include "libslic3r/Format/STEP.hpp"
#include "libslic3r/Utils.hpp"

#include <Standard_Version.hxx>

#include <boost/nowide/args.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Json  = nlohmann::json;
using Clock = std::chrono::steady_clock;

// StepProgressIncdicator::Show() prints progress to std::cout. Suppress that
// output while timing get_triangle_num() so console logging does not dominate
// the measurement (the GUI has no console attached).
class NullBuffer : public std::streambuf
{
protected:
    int overflow(int c) override { return c; }
    int sync() override { return 0; }
};

struct CoutSilencer
{
    NullBuffer      buffer;
    std::streambuf* previous = nullptr;
    CoutSilencer() : previous(std::cout.rdbuf(&buffer)) {}
    ~CoutSilencer() { std::cout.rdbuf(previous); }
};

struct Options
{
    std::filesystem::path output_dir = std::filesystem::u8path("./step_bench_results");
    int                   runs       = 5;
    int                   warmup     = 1;
    double                linear_deflection = 0.003;
    double                angle_deflection  = 0.5;
    bool                  split_compound    = false;
    std::vector<std::filesystem::path> inputs;
    bool help = false;
};

double elapsed_ms(Clock::time_point start, Clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}

int bounded_int(const std::string& value, const std::string& option, int min_value)
{
    std::size_t consumed = 0;
    int         parsed   = 0;
    try {
        parsed = std::stoi(value, &consumed);
    } catch (const std::exception&) {
        throw std::runtime_error("Invalid integer for " + option + ": " + value);
    }
    if (consumed != value.size() || parsed < min_value)
        throw std::runtime_error("Invalid value for " + option + ": " + value);
    return parsed;
}

double positive_double(const std::string& value, const std::string& option)
{
    std::size_t consumed = 0;
    double      parsed   = 0.;
    try {
        parsed = std::stod(value, &consumed);
    } catch (const std::exception&) {
        throw std::runtime_error("Invalid number for " + option + ": " + value);
    }
    if (consumed != value.size() || !(parsed > 0.))
        throw std::runtime_error("Invalid value for " + option + ": " + value);
    return parsed;
}

Options parse_options(int argc, char** argv)
{
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        const auto        value    = [&]() -> std::string {
            if (++index >= argc)
                throw std::runtime_error("Missing value for " + argument);
            return argv[index];
        };
        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--output-dir") {
            options.output_dir = std::filesystem::u8path(value());
        } else if (argument == "--runs") {
            options.runs = bounded_int(value(), argument, 1);
        } else if (argument == "--warmup") {
            options.warmup = bounded_int(value(), argument, 0);
        } else if (argument == "--deflection-linear") {
            options.linear_deflection = positive_double(value(), argument);
        } else if (argument == "--deflection-angle") {
            options.angle_deflection = positive_double(value(), argument);
        } else if (argument == "--split") {
            const std::string split = value();
            if (split == "0")
                options.split_compound = false;
            else if (split == "1")
                options.split_compound = true;
            else
                throw std::runtime_error("Invalid value for --split: " + split + " (expected 0 or 1)");
        } else if (!argument.empty() && argument.front() == '-') {
            throw std::runtime_error("Unknown option: " + argument);
        } else {
            options.inputs.emplace_back(std::filesystem::u8path(argument));
        }
    }
    if (!options.help && options.inputs.empty())
        throw std::runtime_error("At least one STEP input is required (use --help)");
    return options;
}

void write_json(const std::filesystem::path& path, const Json& report)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << report.dump(2) << '\n';
    stream.flush();
    if (!stream)
        throw std::runtime_error("Cannot write report: " + path.u8string());
}

std::string utc_timestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm           utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    std::ostringstream text;
    text << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return text.str();
}

struct PreviewResult
{
    bool     load_ok  = false;
    double   load_ms  = 0.;
    double   mesh_ms  = 0.;
    unsigned triangles = 0;
};

struct FullResult
{
    bool     ok          = false;
    double   total_ms    = 0.;
    double   parse_ms    = -1.;
    double   solid_mesh_ms = -1.;
    double   build_ms    = -1.;
    size_t   objects     = 0;
    size_t   volumes     = 0;
    size_t   facets      = 0;
};

PreviewResult measure_preview(const std::string& path, const Options& options)
{
    PreviewResult result;
    Slic3r::Step  step(path);
    step.m_stop_mesh.store(false);

    const auto t0        = Clock::now();
    const bool loaded    = step.load();
    const auto t1        = Clock::now();
    result.load_ok       = loaded;
    result.load_ms       = elapsed_ms(t0, t1);
    if (loaded) {
        {
            CoutSilencer silencer;
            result.triangles = step.get_triangle_num(options.linear_deflection, options.angle_deflection);
        }
        result.mesh_ms = elapsed_ms(t1, Clock::now());
    }
    return result;
}

FullResult measure_full(const std::string& path, const Options& options)
{
    FullResult    result;
    Slic3r::Model  model;
    bool           cancel = false;
    long           faces  = -1; // keep a local sentinel: the default argument in STEP.hpp allocates.

    const auto t_start = Clock::now();
    auto       t_solid = t_start;
    auto       t_mesh  = t_start;
    bool       got_solid = false;
    bool       got_mesh  = false;
    auto       progress = [&](int stage, int /*current*/, int /*total*/, bool& /*cancel*/) {
        // GET_SOLID is emitted as the named-solid traversal starts; GET_MESH is
        // emitted once meshing/triangulation extraction has finished and model
        // volume construction starts.
        if (stage == Slic3r::LOAD_STEP_STAGE_GET_SOLID && !got_solid) {
            got_solid = true;
            t_solid   = Clock::now();
        }
        if (stage == Slic3r::LOAD_STEP_STAGE_GET_MESH && !got_mesh) {
            got_mesh = true;
            t_mesh   = Clock::now();
        }
    };

    const bool ok = Slic3r::load_step(path.c_str(), &model, cancel, options.linear_deflection, options.angle_deflection,
                                      options.split_compound, progress, nullptr, faces);
    const auto t_end = Clock::now();
    result.ok        = ok && !cancel;
    result.total_ms  = elapsed_ms(t_start, t_end);
    if (got_solid)
        result.parse_ms = elapsed_ms(t_start, t_solid);
    if (got_solid && got_mesh)
        result.solid_mesh_ms = elapsed_ms(t_solid, t_mesh);
    if (got_mesh)
        result.build_ms = elapsed_ms(t_mesh, t_end);

    for (const Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        ++result.objects;
        for (const Slic3r::ModelVolume* volume : object->volumes) {
            if (volume == nullptr)
                continue;
            ++result.volumes;
            result.facets += volume->mesh().facets_count();
        }
    }
    return result;
}

} // namespace

int main(int argc, char** argv)
{
    boost::nowide::args utf8(argc, argv);
    try {
        const Options options = parse_options(argc, argv);
        if (options.help) {
            std::cout << "Usage: step_bench [--output-dir DIR] [--runs N] [--warmup N]\n"
                         "                  [--deflection-linear X] [--deflection-angle Y] [--split 0|1]\n"
                         "                  FILE.step [FILE.step ...]\n\n"
                         "Measures STEP preview (Step::load + Step::get_triangle_num) and full import\n"
                         "(load_step) for each input and writes <output-dir>/result.json.\n"
                         "Default: --output-dir ./step_bench_results --runs 5 --warmup 1\n"
                         "         --deflection-linear 0.003 --deflection-angle 0.5 --split 0\n";
            return 0;
        }

        Slic3r::set_logging_level(2);

        for (const auto& input : options.inputs) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(input, error))
                throw std::runtime_error("Input is not a regular file: " + input.u8string());
        }

        std::error_code error;
        std::filesystem::create_directories(options.output_dir, error);
        if (!std::filesystem::is_directory(options.output_dir, error))
            throw std::runtime_error("Cannot create output directory: " + options.output_dir.u8string());

        Json report = {{"schema", "StepImportBench-v1"},
                       {"occt_version", std::string(OCC_VERSION_COMPLETE)},
                       {"generated_at", utc_timestamp()},
                       {"parameters",
                        {{"runs", options.runs},
                         {"warmup", options.warmup},
                         {"linear_deflection", options.linear_deflection},
                         {"angle_deflection", options.angle_deflection},
                         {"split_compound", options.split_compound},
                         {"hardware_concurrency", std::thread::hardware_concurrency()}}},
                       {"samples", Json::array()}};

        for (const auto& input : options.inputs) {
            const std::string path_u8 = input.u8string();
            const auto        size    = std::filesystem::file_size(input, error);
            Json              sample  = {{"name", input.filename().u8string()},
                                         {"path", path_u8},
                                         {"size_bytes", error ? 0 : static_cast<unsigned long long>(size)},
                                         {"runs", Json::array()}};

            for (int warm = 0; warm < options.warmup; ++warm) {
                (void) measure_preview(path_u8, options);
                (void) measure_full(path_u8, options);
            }

            for (int run = 1; run <= options.runs; ++run) {
                const PreviewResult preview = measure_preview(path_u8, options);
                const FullResult    full    = measure_full(path_u8, options);

                Json row = {{"run", run},
                            {"preview_ok", preview.load_ok},
                            {"preview_load_ms", preview.load_ms},
                            {"preview_mesh_ms", preview.mesh_ms},
                            {"preview_triangles", preview.triangles},
                            {"load_step_ok", full.ok},
                            {"load_step_ms", full.total_ms},
                            {"phase_parse_ms", full.parse_ms},
                            {"phase_solid_mesh_ms", full.solid_mesh_ms},
                            {"phase_build_ms", full.build_ms},
                            {"objects", full.objects},
                            {"volumes", full.volumes},
                            {"facets", full.facets}};
                sample["runs"].push_back(std::move(row));

                std::cout << input.filename().u8string() << " run " << run << ": preview load " << preview.load_ms
                          << " ms + mesh " << preview.mesh_ms << " ms (" << preview.triangles << " tri); load_step "
                          << full.total_ms << " ms (" << full.objects << " objects, " << full.volumes << " volumes, "
                          << full.facets << " facets), ok=" << (full.ok ? "true" : "false") << '\n';
            }
            report["samples"].push_back(std::move(sample));
        }

        const std::filesystem::path report_path = options.output_dir / std::filesystem::u8path("result.json");
        write_json(report_path, report);
        std::cout << "Report: " << report_path.u8string() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 2;
    }
}
