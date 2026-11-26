#define BOOST_TEST_MODULE RadarReaderTest
#include "../querydata/RadarReader.h"
#include <boost/test/included/unit_test.hpp>
#include <cpl_error.h>

using namespace SmartMet::Engine::Querydata;

namespace
{
int errors_seen = 0;

void counting_handler(CPLErr /* level */, CPLErrorNum /* num */, const char* /* msg */)
{
  ++errors_seen;
}
}  // namespace

// The GDAL errors are silenced while the area of an ODIM file is made. When reading the corners
// threw, the silencing handler was left on the handler stack of the thread, and all later GDAL
// errors of the thread were lost.
//
// data/broken_odim.h5 is an ODIM composite (/what object COMP, /where projdef, xsize and ysize,
// a 10x10 /dataset1/data1) whose only corner attribute is /where LR_lon.

BOOST_AUTO_TEST_CASE(failed_odim_area_restores_gdal_error_handler)
{
  CPLPushErrorHandler(counting_handler);
  BOOST_CHECK_THROW(readRadarFile("data/broken_odim.h5", RadarFormat::Odim), std::exception);
  errors_seen = 0;
  CPLError(CE_Warning, CPLE_AppDefined, "test warning");
  CPLPopErrorHandler();
  BOOST_CHECK_EQUAL(errors_seen, 1);
}
