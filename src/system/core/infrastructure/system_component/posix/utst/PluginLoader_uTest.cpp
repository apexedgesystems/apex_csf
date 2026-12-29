/**
 * @file PluginLoader_uTest.cpp
 * @brief Unit tests for PluginLoader's refusals, the error text it keeps
 *        and loads that follow one another from the same path.
 *
 * Of the libraries under plugins/, three are refused (each passes the ABI
 * gate and lacks one factory symbol, or reports another ABI version) and
 * two are complete and differ in their component's name;
 * APEX_TEST_PLUGIN_DIR is where the build puts them.
 */

#include "src/system/core/infrastructure/system_component/posix/inc/PluginLoader.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using system_core::system_component::PluginLoader;

namespace {

constexpr std::uint8_t DLOPEN_FAILED = 17;
constexpr std::uint8_t FACTORY_NOT_FOUND = 18;
constexpr std::uint8_t ABI_MISMATCH = 20;

std::filesystem::path pluginPath(const char* name) {
  return std::filesystem::path(APEX_TEST_PLUGIN_DIR) / name;
}

/// Load a library that lacks SYMBOL and return the error text the loader kept.
std::string errorAfterMissingFactory(const char* library, const char* symbol) {
  const auto PATH = pluginPath(library);
  EXPECT_TRUE(std::filesystem::exists(PATH)) << PATH;

  PluginLoader loader;
  EXPECT_EQ(loader.load(PATH), FACTORY_NOT_FOUND);
  EXPECT_FALSE(loader.isLoaded());
  EXPECT_EQ(loader.component(), nullptr);
  if (loader.lastError() == nullptr) {
    ADD_FAILURE() << "no error text after a refused load";
    return {};
  }
  // The loader has closed the library by now; the text must be its own.
  const std::string TEXT = loader.lastError();
  EXPECT_NE(TEXT.find(symbol), std::string::npos) << TEXT;
  return TEXT;
}

} // namespace

/** @test A library without the create factory is refused, and the reason stays readable. */
TEST(PluginLoaderTest, MissingCreateFactoryLeavesAReadableError) {
  const std::string TEXT =
      errorAfterMissingFactory("SystemComponentTestPlugin_NoCreate.so", "apex_create_component");
  EXPECT_FALSE(TEXT.empty());
}

/** @test A library without the destroy factory is refused, and the reason stays readable. */
TEST(PluginLoaderTest, MissingDestroyFactoryLeavesAReadableError) {
  const std::string TEXT =
      errorAfterMissingFactory("SystemComponentTestPlugin_NoDestroy.so", "apex_destroy_component");
  EXPECT_FALSE(TEXT.empty());
}

/**
 * @test A library built for another plugin ABI version is refused before
 *       either factory is called, and the reason says so.
 */
TEST(PluginLoaderTest, AnotherAbiVersionIsRefusedBeforeAnyFactoryCall) {
  const auto PATH = pluginPath("SystemComponentTestPlugin_OtherAbi.so");
  ASSERT_TRUE(std::filesystem::exists(PATH)) << PATH;

  PluginLoader loader;
  EXPECT_EQ(loader.load(PATH), ABI_MISMATCH);
  EXPECT_FALSE(loader.isLoaded());
  EXPECT_EQ(loader.component(), nullptr);
  ASSERT_NE(loader.lastError(), nullptr);
  EXPECT_NE(std::string(loader.lastError()).find("ABI version mismatch"), std::string::npos)
      << loader.lastError();
}

/** @test A path that cannot be opened is refused with the linker's reason. */
TEST(PluginLoaderTest, UnopenablePathLeavesAReadableError) {
  PluginLoader loader;
  EXPECT_EQ(loader.load(pluginPath("no_such_plugin.so")), DLOPEN_FAILED);
  EXPECT_FALSE(loader.isLoaded());
  ASSERT_NE(loader.lastError(), nullptr);
  EXPECT_NE(std::string(loader.lastError()).find("no_such_plugin.so"), std::string::npos);
}

/**
 * @test A load opens the file its path names at that moment, also while a
 *       library opened earlier from the same path is still loaded: each
 *       loader holds the component of the file it was given. Loads of one
 *       unchanged file share its mapped library.
 */
TEST(PluginLoaderTest, ALoadOpensTheFileNowAtThePathWhileAnEarlierOneIsLoaded) {
  const auto DIR =
      std::filesystem::temp_directory_path() / ("apex_plugin_loader_" + std::to_string(::getpid()));
  std::filesystem::remove_all(DIR);
  std::filesystem::create_directories(DIR);
  const auto PATH = DIR / "Named_0.so";
  const auto ASIDE = DIR / "aside.so";

  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"), PATH);
  PluginLoader first;
  ASSERT_EQ(first.load(PATH), 0) << first.lastError();
  ASSERT_NE(first.component(), nullptr);
  EXPECT_STREQ(first.component()->componentName(), "NamedFirst");

  // The first file moves aside and another takes the path, as a bank swap
  // and a later upload do.
  std::filesystem::rename(PATH, ASIDE);
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedSecond.so"), PATH);
  PluginLoader second;
  ASSERT_EQ(second.load(PATH), 0) << second.lastError();
  ASSERT_NE(second.component(), nullptr);
  EXPECT_STREQ(second.component()->componentName(), "NamedSecond");
  EXPECT_EQ(second.path(), PATH);
  EXPECT_STREQ(first.component()->componentName(), "NamedFirst");

  // The same file again: another instance out of the library already mapped
  // (the name is one string in that library).
  PluginLoader third;
  ASSERT_EQ(third.load(PATH), 0) << third.lastError();
  ASSERT_NE(third.component(), nullptr);
  EXPECT_NE(third.component(), second.component());
  EXPECT_EQ(third.component()->componentName(), second.component()->componentName());

  // The first file back at the path is the first library again.
  std::filesystem::remove(PATH);
  std::filesystem::rename(ASIDE, PATH);
  PluginLoader fourth;
  ASSERT_EQ(fourth.load(PATH), 0) << fourth.lastError();
  ASSERT_NE(fourth.component(), nullptr);
  EXPECT_NE(fourth.component(), first.component());
  EXPECT_EQ(fourth.component()->componentName(), first.component()->componentName());

  first.unload();
  second.unload();
  third.unload();
  fourth.unload();
  std::filesystem::remove_all(DIR);
}

/**
 * @test Over a long run of loads from one path, with every earlier library
 *       still loaded, each load gets the file then at the path. Which of
 *       two files is there follows no period: a load number cut to its low
 *       bits would bring back a library of the other file.
 */
TEST(PluginLoaderTest, EveryLoadOfALongRunGetsTheFileThenAtThePath) {
  constexpr std::size_t LOADS = 40;
  const auto DIR = std::filesystem::temp_directory_path() /
                   ("apex_plugin_loader_alt_" + std::to_string(::getpid()));
  std::filesystem::remove_all(DIR);
  std::filesystem::create_directories(DIR);
  const auto PATH = DIR / "Named_0.so";
  const std::array<std::filesystem::path, 2> HOME = {DIR / "first.so", DIR / "second.so"};
  const std::array<const char*, 2> NAME = {"NamedFirst", "NamedSecond"};
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"), HOME[0]);
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedSecond.so"), HOME[1]);

  std::vector<PluginLoader> loaders(LOADS);
  for (std::size_t i = 0; i < LOADS; ++i) {
    // The parity of the ones in I: the same for no two numbers a power of two apart.
    std::size_t which = 0;
    for (std::size_t bits = i; bits != 0U; bits >>= 1U) {
      which ^= bits & 1U;
    }
    const std::size_t WHICH = which;
    std::filesystem::rename(HOME[WHICH], PATH);
    const std::uint8_t RC = loaders[i].load(PATH);
    std::filesystem::rename(PATH, HOME[WHICH]);
    ASSERT_EQ(RC, 0) << "load " << i << ": " << loaders[i].lastError();
    ASSERT_NE(loaders[i].component(), nullptr);
    EXPECT_STREQ(loaders[i].component()->componentName(), NAME[WHICH]) << "load " << i;
  }

  loaders.clear();
  std::filesystem::remove_all(DIR);
}

/**
 * @test A load through another spelling of a path opens the file now at
 *       the path, while the library opened through the first spelling is
 *       still loaded: "dir/./name" and then "dir/name" after the file was
 *       replaced. The three rounds stand one load apart, so the first
 *       load of a round has an even number above zero in one of them and
 *       an odd number in another, whatever was loaded before the test.
 */
TEST(PluginLoaderTest, AnotherSpellingOfThePathGetsTheFileNowThere) {
  const auto DIR = std::filesystem::temp_directory_path() /
                   ("apex_plugin_loader_spell_" + std::to_string(::getpid()));
  std::filesystem::remove_all(DIR);
  std::filesystem::create_directories(DIR);
  const auto PATH = DIR / "Named_0.so";
  const auto DOTTED = DIR / "." / "Named_0.so";
  const auto ASIDE = DIR / "aside.so";

  constexpr std::size_t ROUNDS = 3;
  std::vector<PluginLoader> loaders(ROUNDS * 3U);
  for (std::size_t round = 0; round < ROUNDS; ++round) {
    PluginLoader& first = loaders[round * 3U];
    PluginLoader& second = loaders[(round * 3U) + 1U];

    std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"), PATH);
    ASSERT_EQ(first.load(DOTTED), 0) << first.lastError();
    ASSERT_NE(first.component(), nullptr);
    EXPECT_STREQ(first.component()->componentName(), "NamedFirst") << "round " << round;

    std::filesystem::rename(PATH, ASIDE);
    std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedSecond.so"), PATH);
    ASSERT_EQ(second.load(PATH), 0) << second.lastError();
    ASSERT_NE(second.component(), nullptr);
    EXPECT_STREQ(second.component()->componentName(), "NamedSecond") << "round " << round;
    EXPECT_STREQ(first.component()->componentName(), "NamedFirst") << "round " << round;

    std::filesystem::remove(PATH);
    std::filesystem::remove(ASIDE);

    // One load between the rounds.
    PluginLoader& between = loaders[(round * 3U) + 2U];
    std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"), ASIDE);
    ASSERT_EQ(between.load(ASIDE), 0) << between.lastError();
    std::filesystem::remove(ASIDE);
  }

  loaders.clear();
  std::filesystem::remove_all(DIR);
}

/**
 * @test Over a run of loads that goes round the spellings of one path
 *       (repeated separators, "." components, a directory entered and
 *       left again, a symbolic link to the directory), with every earlier
 *       library still loaded, each load gets the file then at the path.
 */
TEST(PluginLoaderTest, EverySpellingOfThePathGetsTheFileThenThere) {
  constexpr std::size_t LOADS = 42;
  const auto BASE = std::filesystem::temp_directory_path() /
                    ("apex_plugin_loader_spellings_" + std::to_string(::getpid()));
  std::filesystem::remove_all(BASE);
  const auto DIR = BASE / "bank";
  std::filesystem::create_directories(DIR / "sub");
  std::filesystem::create_directory_symlink(DIR, BASE / "link");
  const auto PATH = DIR / "Named_0.so";
  const std::array<std::string, 7> SPELLING = {
      DIR.string() + "/Named_0.so",
      DIR.string() + "/./Named_0.so",
      DIR.string() + "//Named_0.so",
      DIR.string() + "/.//./Named_0.so",
      DIR.string() + "/././Named_0.so",
      DIR.string() + "/sub/../Named_0.so",
      (BASE / "link").string() + "/Named_0.so",
  };
  const std::array<std::filesystem::path, 2> HOME = {DIR / "first.so", DIR / "second.so"};
  const std::array<const char*, 2> NAME = {"NamedFirst", "NamedSecond"};
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"), HOME[0]);
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedSecond.so"), HOME[1]);

  std::vector<PluginLoader> loaders(LOADS);
  for (std::size_t i = 0; i < LOADS; ++i) {
    // The parity of the ones in I: the same for no two numbers a power of two apart.
    std::size_t which = 0;
    for (std::size_t bits = i; bits != 0U; bits >>= 1U) {
      which ^= bits & 1U;
    }
    const std::size_t WHICH = which;
    const std::string& spelling = SPELLING[i % SPELLING.size()];
    std::filesystem::rename(HOME[WHICH], PATH);
    const std::uint8_t RC = loaders[i].load(spelling);
    std::filesystem::rename(PATH, HOME[WHICH]);
    ASSERT_EQ(RC, 0) << "load " << i << " of " << spelling << ": " << loaders[i].lastError();
    ASSERT_NE(loaders[i].component(), nullptr);
    EXPECT_STREQ(loaders[i].component()->componentName(), NAME[WHICH])
        << "load " << i << " of " << spelling;
  }

  loaders.clear();
  std::filesystem::remove_all(BASE);
}

/** @test A file name with no directory is the file of that name in the working directory. */
TEST(PluginLoaderTest, AFileNameAloneIsTakenFromTheWorkingDirectory) {
  const auto DIR = std::filesystem::temp_directory_path() /
                   ("apex_plugin_loader_cwd_" + std::to_string(::getpid()));
  std::filesystem::remove_all(DIR);
  std::filesystem::create_directories(DIR);
  std::filesystem::copy_file(pluginPath("SystemComponentTestPlugin_NamedFirst.so"),
                             DIR / "Named_0.so");
  const auto BEFORE = std::filesystem::current_path();
  std::filesystem::current_path(DIR);

  PluginLoader loader;
  const std::uint8_t RC = loader.load("Named_0.so");
  std::filesystem::current_path(BEFORE);
  ASSERT_EQ(RC, 0) << loader.lastError();
  ASSERT_NE(loader.component(), nullptr);
  EXPECT_STREQ(loader.component()->componentName(), "NamedFirst");

  loader.unload();
  std::filesystem::remove_all(DIR);
}

/** @test The error text moves with the loader. */
TEST(PluginLoaderTest, ErrorTextMovesWithTheLoader) {
  PluginLoader first;
  ASSERT_EQ(first.load(pluginPath("SystemComponentTestPlugin_NoCreate.so")), FACTORY_NOT_FOUND);
  ASSERT_NE(first.lastError(), nullptr);
  const std::string TEXT = first.lastError();

  PluginLoader constructed(std::move(first));
  ASSERT_NE(constructed.lastError(), nullptr);
  EXPECT_EQ(std::string(constructed.lastError()), TEXT);

  PluginLoader assigned;
  assigned = std::move(constructed);
  ASSERT_NE(assigned.lastError(), nullptr);
  EXPECT_EQ(std::string(assigned.lastError()), TEXT);
}

/** @test A fresh loader has nothing loaded and no error. */
TEST(PluginLoaderTest, FreshLoaderHasNoError) {
  const PluginLoader LOADER;
  EXPECT_FALSE(LOADER.isLoaded());
  EXPECT_EQ(LOADER.component(), nullptr);
  EXPECT_EQ(LOADER.lastError(), nullptr);
}
