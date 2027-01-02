#include <catch2/catch_test_macros.hpp>
#include <atomic>
#include <locale>
#include <random>
#include <regex>
#include <thread>
#include <vector>

namespace Slic3r {
std::string sanitize_instance_name(const std::string& name);
}

namespace {
struct NameLocaleScope
{
    std::locale previous = std::locale();
    explicit NameLocaleScope(const std::locale& locale) { std::locale::global(locale); }
    ~NameLocaleScope() { std::locale::global(previous); }
};
struct NameNumbers : std::numpunct<char>
{
    char        do_decimal_point() const override { return ','; }
    std::string do_grouping() const override { return "\3"; }
};
std::string legacy_sanitize_name(const std::string& name)
{
    std::string result = std::regex_replace(name, std::regex("[ !@#$%^&*()=+\\[\\]{};:\",']+"), "_");
    if (!result.empty() && result.front() == '_')
        result.erase(result.begin());
    if (!result.empty() && result.back() == '_')
        result.erase(result.end() - 1);
    return result;
}
struct NameResult
{
    std::string value;
    int         regex_error = -1;
};
template<class Function> NameResult name_result(Function function, const std::string& text)
{
    try {
        return {function(text), -1};
    } catch (const std::regex_error& error) {
        return {{}, int(error.code())};
    }
}
} // namespace

TEST_CASE("Instance name sanitizer preserves literal bytes and single underscore trims", "[GCode][InstanceName]")
{
    NameLocaleScope locale(std::locale::classic());
    for (const auto& pair :
         std::vector<std::pair<std::string, std::string>>{{"", ""},
                                                          {"_", ""},
                                                          {"__", ""},
                                                          {"___", "_"},
                                                          {"__name__", "_name_"},
                                                          {"  name ! ", "name"},
                                                          {"a !@#$%^&*()=+[]{};:\",'b", "a_b"},
                                                          {"a/b\\c.-\t\n", "a/b\\c.-\t\n"},
                                                          {u8"三角龙 3.18.3mf", u8"三角龙_3.18.3mf"},
                                                          {std::string({'a', '\0', ' ', '!', 'b'}), std::string({'a', '\0', '_', 'b'})}})
        REQUIRE(Slic3r::sanitize_instance_name(pair.first) == pair.second);
    // get_instance_name's two passes are intentionally retained by the change.
    REQUIRE(Slic3r::sanitize_instance_name(Slic3r::sanitize_instance_name("___")) == "");
}

TEST_CASE("Instance name sanitizer matches legacy regex outputs and failures across locales", "[GCode][InstanceName]")
{
    std::vector<std::string> corpus = {"",
                                       "__name__",
                                       u8"三角龙3.18.3mf",
                                       "  [part](copy) !",
                                       std::string(20000, '!'),
                                       std::string(20000, 'x'),
                                       std::string(20000, '_'),
                                       std::string({'x', '\0', '!', 'y'})};
    std::mt19937             random(67329);
    for (size_t i = 0; i < 512; ++i) {
        std::string name;
        for (size_t j = 0, length = random() % 96; j < length; ++j)
            name.push_back(static_cast<char>(random() & 255));
        corpus.push_back(std::move(name));
    }
    // A nonclassic first use must not determine the later classic cache's locale.
    for (const auto& locale : {std::locale(std::locale::classic(), new NameNumbers), std::locale::classic()}) {
        NameLocaleScope scope(locale);
        for (const auto& name : corpus) {
            const auto expected = name_result(legacy_sanitize_name, name);
            const auto actual   = name_result(Slic3r::sanitize_instance_name, name);
            REQUIRE(actual.regex_error == expected.regex_error);
            REQUIRE(actual.value == expected.value);
        }
    }
}

TEST_CASE("Cached classic instance name regex supports concurrent const matching", "[GCode][InstanceName]")
{
    NameLocaleScope          locale(std::locale::classic());
    std::atomic<bool>        correct{true};
    std::vector<std::thread> workers;
    for (size_t thread = 0; thread < 4; ++thread)
        workers.emplace_back([&]() {
            for (size_t i = 0; i < 200; ++i)
                if (Slic3r::sanitize_instance_name(" __part ! copy__ ") != legacy_sanitize_name(" __part ! copy__ "))
                    correct = false;
        });
    for (auto& worker : workers)
        worker.join();
    REQUIRE(correct.load());
}
