#define BOOST_TEST_MODULE RadarCatalogTest
#include "../querydata/RadarCatalog.h"
#include <boost/test/included/unit_test.hpp>
#include <filesystem>
#include <string>
#include <unistd.h>

using namespace SmartMet::Engine::Querydata;
namespace fs = std::filesystem;

namespace
{
const char* const frame =
    "/usr/share/smartmet/test/data/radar/geotiff/radar_anjalankoski_dbzh-cappi_3067/"
    "202607181815_radar_anjalankoski_dbzh-cappi_500m.tif";

struct TmpDir
{
  fs::path dir = fs::temp_directory_path() / ("radarcatalogtest_" + std::to_string(::getpid()));
  TmpDir() { fs::create_directories(dir); }
  ~TmpDir() { fs::remove_all(dir); }
  fs::path add(const std::string& name) const
  {
    fs::copy_file(frame, dir / name);
    return dir / name;
  }
};
}  // namespace

// The directory monitor reports only the new and modified files of a producer. The frames
// catalogued earlier must be kept when a new one arrives, and dropped only when their
// files are gone.

BOOST_AUTO_TEST_CASE(new_frames_are_added_to_the_catalog)
{
  TmpDir tmp;
  RadarCatalog catalog;

  const auto a = tmp.add("a.tif");
  const auto b = tmp.add("b.tif");
  BOOST_CHECK_EQUAL(catalog.update("radar", {a, b}), 2U);

  const auto c = tmp.add("c.tif");
  BOOST_CHECK_EQUAL(catalog.update("radar", {c}), 3U);
  BOOST_CHECK_EQUAL(catalog.frameCount("radar"), 3U);

  fs::remove(a);
  const auto d = tmp.add("d.tif");
  BOOST_CHECK_EQUAL(catalog.update("radar", {d}), 3U);

  bool has_a = false;
  for (const auto& f : catalog.frames("radar"))
    if (f.path == a)
      has_a = true;
  BOOST_CHECK(!has_a);
}
