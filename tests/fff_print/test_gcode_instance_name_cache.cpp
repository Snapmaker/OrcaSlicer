#include <catch2/catch_test_macros.hpp>
#include "libslic3r/GCode.hpp"
#include "test_data.hpp"
#include <boost/format.hpp>
#include <locale>
#include <regex>

namespace Slic3r {
struct GCodeInstanceNameCacheTestAccess
{
    static const std::string& name(GCode& generator, const PrintObject* object, size_t instance)
    {
        return generator.cached_instance_name(object, instance);
    }
    static void   begin_export(GCode& generator) { generator.clear_instance_name_cache(); }
    static size_t size(const GCode& generator)
    {
        size_t count = 0;
        for (const auto& object : generator.m_instance_names)
            count += object.second.size();
        return count;
    }
};
} // namespace Slic3r

namespace {
struct CacheLocaleScope
{
    std::locale previous = std::locale();
    explicit CacheLocaleScope(const std::locale& locale) { std::locale::global(locale); }
    ~CacheLocaleScope() { std::locale::global(previous); }
};
struct CacheNumbers : std::numpunct<char>
{
    std::string do_grouping() const override { return "\3"; }
    char        do_thousands_sep() const override { return '!'; }
};
std::string original_instance_name(const Slic3r::PrintObject* object, size_t instance)
{
    const auto sanitize = [](const std::string& text) {
        std::string result = std::regex_replace(text, std::regex("[ !@#$%^&*()=+\\[\\]{};:\",']+"), "_");
        if (!result.empty() && result.front() == '_')
            result.erase(result.begin());
        if (!result.empty() && result.back() == '_')
            result.erase(result.end() - 1);
        return result;
    };
    const auto object_name = sanitize(object->model_object()->name);
    return sanitize((boost::format("%1%_id_%2%_copy_%3%") % object_name % object->get_id() % instance).str());
}
} // namespace

TEST_CASE("Final instance names reuse stable entries and reset between exports", "[GCode][InstanceNameCache]")
{
    using namespace Slic3r;
    CacheLocaleScope locale(std::locale::classic());
    Print            print;
    Model            model;
    Test::init_print({make_cube(2, 2, 2)}, print, model);
    REQUIRE(print.objects().size() == 1);
    PrintObject* object = print.objects_mutable().front();
    object->set_id(17);
    GCode generator;
    for (const std::string& text :
         {std::string("___"), std::string("__name__"), std::string(u8"三角龙 !"), std::string({'a', '\0', '!', 'b'}), std::string()}) {
        GCodeInstanceNameCacheTestAccess::begin_export(generator);
        REQUIRE(GCodeInstanceNameCacheTestAccess::size(generator) == 0);
        const_cast<ModelObject*>(object->model_object())->name = text;
        const auto         expected                            = original_instance_name(object, 0);
        const std::string* saved                               = &GCodeInstanceNameCacheTestAccess::name(generator, object, 0);
        REQUIRE(*saved == expected);
        for (size_t repeat = 0; repeat < 100; ++repeat) {
            REQUIRE(&GCodeInstanceNameCacheTestAccess::name(generator, object, 0) == saved);
            REQUIRE(*saved == expected);
        }
        REQUIRE(GCodeInstanceNameCacheTestAccess::name(generator, object, 1) == original_instance_name(object, 1));
        REQUIRE(*saved == expected); // A new instance must not invalidate previous references.
        REQUIRE(GCodeInstanceNameCacheTestAccess::size(generator) == 2);
    }
    // Simulate the next export using the SAME generator and object addresses.
    GCodeInstanceNameCacheTestAccess::begin_export(generator);
    const_cast<ModelObject*>(object->model_object())->name = "renamed model !";
    object->set_id(2345);
    REQUIRE(GCodeInstanceNameCacheTestAccess::name(generator, object, 0) == original_instance_name(object, 0));
    REQUIRE(GCodeInstanceNameCacheTestAccess::size(generator) == 1);
}

TEST_CASE("Nonclassic final names retain per-call formatting without persistent entries", "[GCode][InstanceNameCache]")
{
    using namespace Slic3r;
    CacheLocaleScope locale(std::locale(std::locale::classic(), new CacheNumbers));
    Print            print;
    Model            model;
    Test::init_print({make_cube(2, 2, 2)}, print, model);
    PrintObject* object = print.objects_mutable().front();
    GCode        generator;
    object->set_id(1234567);
    for (const std::string& text : {"old !", "new !"}) {
        const_cast<ModelObject*>(object->model_object())->name = text;
        REQUIRE(GCodeInstanceNameCacheTestAccess::name(generator, object, 2345678) == original_instance_name(object, 2345678));
        REQUIRE(GCodeInstanceNameCacheTestAccess::size(generator) == 0);
    }
}
