#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Format/AssimpImport.hpp"
#include "libslic3r/TexturePainting.hpp"

#include <array>
#include <set>
#include <string>

using namespace Slic3r;

namespace {

std::string assimp_path(const char *name)
{
    return std::string(TEST_DATA_DIR) + "/test_assimp/" + name;
}

} // namespace

// Regression for MR720 i6: solid baseColorFactor materials carry no bitmap, so
// the import gate used to see neither textures nor precomputed face colours and
// both regions inherited the default filament.
TEST_CASE("Solid materials become per-face colours", "[assimp]")
{
    TexturedMesh mesh;
    std::string  error;
    REQUIRE(load_assimp_textured_model(assimp_path("two_material_solid.gltf"), mesh, &error));

    REQUIRE(mesh.textures.empty());
    REQUIRE(mesh.indices.size() == 12);
    REQUIRE(mesh.precomputed_face_colors.size() == mesh.indices.size());

    const std::set<std::array<std::size_t, 3>> colors(
        mesh.precomputed_face_colors.begin(), mesh.precomputed_face_colors.end());
    REQUIRE(colors.size() == 2);
    REQUIRE(colors.count({255, 0, 0}) == 1);
    REQUIRE(colors.count({0, 255, 0}) == 1);

    // The dialog's compute path: two clusters, each matched to its own filament.
    PaintedMesh             painted;
    TexturePaintingSettings settings;
    settings.target_colors_num = 4;
    REQUIRE(face_colors_to_painting(mesh, painted, settings));
    REQUIRE(painted.cluster_colors.size() == 2);
    REQUIRE(painted.face_colors.size() == painted.indices.size());

    const std::vector<std::array<float, 4>> filaments = {{1.f, 0.f, 0.f, 1.f}, {0.f, 1.f, 0.f, 1.f}};
    const std::vector<FilamentMatch>        matches = match_clusters_to_filaments(painted.cluster_colors, filaments, {});
    REQUIRE(matches.size() == 2);
    for (const FilamentMatch &match : matches) {
        if (match.cluster_color == std::array<std::size_t, 3>{255, 0, 0})
            REQUIRE(match.filament_index == 0);
        else if (match.cluster_color == std::array<std::size_t, 3>{0, 255, 0})
            REQUIRE(match.filament_index == 1);
        else
            FAIL("unexpected cluster colour");
    }
}

// A single flat colour has nothing to simplify or map: keep the plain geometry
// path so untextured single-material models do not open the import dialog.
TEST_CASE("A single solid material stays on the geometry path", "[assimp]")
{
    TexturedMesh mesh;
    REQUIRE(load_assimp_textured_model(assimp_path("single_material_solid.gltf"), mesh, nullptr));

    REQUIRE(mesh.textures.empty());
    REQUIRE(mesh.indices.size() == 6);
    REQUIRE(mesh.precomputed_face_colors.empty());
}

// Multi-texture models pack their bitmaps into one vertical atlas. The remapped
// atlas UVs must use the same (dim - 1) texel convention as get_pixel_color();
// mapping by the full extents put each band's edge rows between two bitmaps, so
// bilinear taps blended neighbouring colours and a two-colour model reported
// hundreds of distinct samples (and painted blended colours along the seams).
TEST_CASE("Multi-texture atlas keeps flat colours flat", "[assimp]")
{
    auto flat_texture = [](unsigned char r, unsigned char g, unsigned char b) {
        TextureImage img;
        img.width    = 8;
        img.height   = 8;
        img.channels = 3;
        img.data.resize(8 * 8 * 3);
        for (size_t p = 0; p < 8 * 8; ++p) {
            img.data[p * 3 + 0] = r;
            img.data[p * 3 + 1] = g;
            img.data[p * 3 + 2] = b;
        }
        return img;
    };

    // Closed tetrahedron; one of its faces has all three UVs in v = 0.95..1, the
    // band that used to bleed into the next atlas row.
    auto add_tetrahedron = [](TexturedMesh &mesh, float x, int material) {
        const int base = static_cast<int>(mesh.vertices.size());
        mesh.vertices.push_back({x, 0.f, 0.f});
        mesh.vertices.push_back({x + 1.f, 0.f, 0.f});
        mesh.vertices.push_back({x, 1.f, 0.f});
        mesh.vertices.push_back({x, 0.f, 1.f});
        mesh.uvs.push_back({0.f, 0.95f});
        mesh.uvs.push_back({1.f, 0.95f});
        mesh.uvs.push_back({0.5f, 1.f});
        mesh.uvs.push_back({0.5f, 0.5f});
        const std::array<std::array<int, 3>, 4> faces = {{{{0, 2, 1}}, {{0, 1, 3}}, {{1, 2, 3}}, {{2, 0, 3}}}};
        for (const auto &face : faces) {
            mesh.indices.push_back({base + face[0], base + face[1], base + face[2]});
            mesh.material_ids.push_back(material);
        }
    };

    TexturedMesh mesh;
    add_tetrahedron(mesh, 0.f, 0);
    add_tetrahedron(mesh, 3.f, 1);
    mesh.textures.push_back(flat_texture(255, 0, 0));
    mesh.textures.push_back(flat_texture(0, 255, 0));
    mesh.material_texture_map = {0, 1};
    mesh.material_colors.push_back({1.f, 0.f, 0.f, 1.f});
    mesh.material_colors.push_back({0.f, 1.f, 0.f, 1.f});

    PaintedMesh             painted;
    TexturePaintingSettings settings;
    settings.oversampling_iters = 1;
    std::vector<std::array<std::size_t, 3>> sampled;
    REQUIRE(texture_to_painting(mesh, painted, settings, nullptr, nullptr, &sampled));
    REQUIRE(!sampled.empty());

    const std::set<std::array<std::size_t, 3>> colors(sampled.begin(), sampled.end());
    REQUIRE(colors.size() == 2);
    REQUIRE(colors.count({255, 0, 0}) == 1);
    REQUIRE(colors.count({0, 255, 0}) == 1);
}

// A model can mix one bitmap with a baseColorFactor-only material. The solid
// swatch is appended as the atlas's last two rows; targeting the very last row
// makes its UV exactly 1.0, which get_pixel_color() wraps back to row 0 (the
// bitmap), so the solid cube was painted with the texture colour.
TEST_CASE("A solid material after a texture keeps its own colour", "[assimp]")
{
    auto flat_texture = [](unsigned char r, unsigned char g, unsigned char b) {
        TextureImage img;
        img.width    = 16;
        img.height   = 16;
        img.channels = 3;
        img.data.resize(16 * 16 * 3);
        for (size_t p = 0; p < 16 * 16; ++p) {
            img.data[p * 3 + 0] = r;
            img.data[p * 3 + 1] = g;
            img.data[p * 3 + 2] = b;
        }
        return img;
    };

    auto add_tetrahedron = [](TexturedMesh &mesh, float x, int material) {
        const int base = static_cast<int>(mesh.vertices.size());
        mesh.vertices.push_back({x, 0.f, 0.f});
        mesh.vertices.push_back({x + 1.f, 0.f, 0.f});
        mesh.vertices.push_back({x, 1.f, 0.f});
        mesh.vertices.push_back({x, 0.f, 1.f});
        mesh.uvs.push_back({0.f, 0.f});
        mesh.uvs.push_back({1.f, 0.f});
        mesh.uvs.push_back({0.f, 1.f});
        mesh.uvs.push_back({1.f, 1.f});
        const std::array<std::array<int, 3>, 4> faces = {{{{0, 2, 1}}, {{0, 1, 3}}, {{1, 2, 3}}, {{2, 0, 3}}}};
        for (const auto &face : faces) {
            mesh.indices.push_back({base + face[0], base + face[1], base + face[2]});
            mesh.material_ids.push_back(material);
        }
    };

    TexturedMesh mesh;
    add_tetrahedron(mesh, 0.f, 0); // bitmap material
    add_tetrahedron(mesh, 3.f, 1); // baseColorFactor-only material
    mesh.textures.push_back(flat_texture(0, 255, 0));
    mesh.material_texture_map = {0, -1};
    mesh.material_colors.push_back({0.f, 1.f, 0.f, 1.f});
    mesh.material_colors.push_back({1.f, 0.f, 0.f, 1.f});

    PaintedMesh             painted;
    TexturePaintingSettings settings;
    settings.oversampling_iters = 1;
    std::vector<std::array<std::size_t, 3>> sampled;
    REQUIRE(texture_to_painting(mesh, painted, settings, nullptr, nullptr, &sampled));
    REQUIRE(!sampled.empty());

    const std::set<std::array<std::size_t, 3>> colors(sampled.begin(), sampled.end());
    REQUIRE(colors.size() == 2);
    REQUIRE(colors.count({0, 255, 0}) == 1);
    REQUIRE(colors.count({255, 0, 0}) == 1);
}
