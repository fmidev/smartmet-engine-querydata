#define BOOST_TEST_MODULE EnvelopeTest
#include "../querydata/Envelope.h"
#include <boost/test/included/unit_test.hpp>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiGdalArea.h>
#include <newbase/NFmiLatLonArea.h>
#include <newbase/NFmiQueryData.h>
#include <newbase/NFmiQueryDataUtil.h>
#include <newbase/NFmiRotatedLatLonArea.h>
#include <newbase/NFmiStereographicArea.h>
#include <newbase/NFmiTimeList.h>
#include <memory>
#include <string>

using namespace SmartMet::Engine::Querydata;

namespace
{
// The envelope of querydata with the given area and grid size

struct Box
{
  double west;
  double south;
  double east;
  double north;
};

Box envelope(const NFmiArea& area, unsigned long nx, unsigned long ny)
{
  NFmiParamBag pbag;
  pbag.Add(NFmiDataIdent(NFmiParam(kFmiTemperature, "test", kFloatMissing, kFloatMissing,
                                   kFloatMissing, kFloatMissing, "%.1f", kLinearly)));

  NFmiMetTime t(2026, 1, 1, 12, 0, 0);
  NFmiTimeList tlist;
  tlist.Add(new NFmiMetTime(t));

  NFmiGrid grid(&area, nx, ny);

  NFmiParamDescriptor pdesc(pbag);
  NFmiTimeDescriptor tdesc(t, tlist);
  NFmiHPlaceDescriptor hdesc(grid);
  NFmiVPlaceDescriptor vdesc;
  NFmiQueryInfo info(pdesc, tdesc, hdesc, vdesc);

  std::shared_ptr<NFmiQueryData> data(NFmiQueryDataUtil::CreateEmptyData(info));
  auto qi = std::make_shared<NFmiFastQueryInfo>(data.get());

  WGS84Envelope env(qi);
  return {env.getRangeLon().getMin(), env.getRangeLat().getMin(), env.getRangeLon().getMax(),
          env.getRangeLat().getMax()};
}
}  // namespace

// The edges of a grid around a pole do not reach the pole, and their longitudes do not cover
// the grid: the envelope was that of the ring of the edges

BOOST_AUTO_TEST_CASE(grid_around_the_north_pole)
{
  NFmiStereographicArea area(NFmiPoint(-45, 77.1), NFmiPoint(135, 77.1), 0);
  const auto box = envelope(area, 20, 20);

  BOOST_CHECK_EQUAL(box.west, -180);
  BOOST_CHECK_EQUAL(box.east, 180);
  BOOST_CHECK_CLOSE(box.south, 77.1, 0.001);
  BOOST_CHECK_EQUAL(box.north, 90);
}

BOOST_AUTO_TEST_CASE(grid_around_the_south_pole)
{
  // The North Pole cannot be projected, but it still gets coordinates inside the grid
  NFmiGdalArea area("WGS84",
                    std::string("+proj=stere +lat_0=-90 +lat_ts=-60 +lon_0=0 +R=6371220 "
                                "+units=m +no_defs"),
                    NFmiPoint(-135, -77.1),
                    NFmiPoint(45, -77.1));
  const auto box = envelope(area, 20, 20);

  BOOST_CHECK_EQUAL(box.west, -180);
  BOOST_CHECK_EQUAL(box.east, 180);
  BOOST_CHECK_EQUAL(box.south, -90);
  BOOST_CHECK_CLOSE(box.north, -77.1, 0.001);
}

// The North Pole is at the longitude 0 and the latitude 30 of a rotated latlon grid whose south
// pole is at 30S

BOOST_AUTO_TEST_CASE(rotated_grid_around_the_north_pole)
{
  NFmiRotatedLatLonArea area(NFmiPoint(-20, 10),
                             NFmiPoint(20, 50),
                             NFmiPoint(0, -30),
                             NFmiPoint(0, 0),
                             NFmiPoint(1, 1),
                             true);
  const auto box = envelope(area, 21, 21);

  BOOST_CHECK_EQUAL(box.west, -180);
  BOOST_CHECK_EQUAL(box.east, 180);
  BOOST_CHECK_EQUAL(box.north, 90);
  BOOST_CHECK_GT(box.south, 45);
  BOOST_CHECK_LT(box.south, 80);
}

// A grid which does not reach the pole gets the envelope of its edges

BOOST_AUTO_TEST_CASE(grid_south_of_the_pole)
{
  NFmiStereographicArea area(NFmiPoint(6, 51.3), NFmiPoint(49, 70.2), 20);
  const auto box = envelope(area, 30, 30);

  BOOST_CHECK_GT(box.west, -15);
  BOOST_CHECK_LT(box.west, 6);
  BOOST_CHECK_CLOSE(box.east, 49, 0.001);
  BOOST_CHECK_CLOSE(box.south, 51.3, 0.001);
  // The northern edge is closest to the pole in the middle
  BOOST_CHECK_GT(box.north, 72);
  BOOST_CHECK_LT(box.north, 73);
}

// All the points of the northern edge of a latlon grid may be at the pole: the grid covers its
// own longitudes only

BOOST_AUTO_TEST_CASE(latlon_grid_up_to_the_pole)
{
  NFmiLatLonArea area(NFmiPoint(0, 60), NFmiPoint(90, 90));
  const auto box = envelope(area, 10, 4);

  BOOST_CHECK_CLOSE(box.west + 1, 1.0, 0.001);
  BOOST_CHECK_CLOSE(box.east, 90, 0.001);
  BOOST_CHECK_CLOSE(box.south, 60, 0.001);
  BOOST_CHECK_CLOSE(box.north, 90, 0.001);
}

// The pole at a corner of the grid is not inside the grid, which covers a quarter of the
// longitudes

BOOST_AUTO_TEST_CASE(grid_with_the_pole_at_a_corner)
{
  NFmiStereographicArea area(NFmiPoint(-45, 70), NFmiPoint(0, 90), 0);
  const auto box = envelope(area, 10, 10);

  BOOST_CHECK_LT(box.east - box.west, 91);
  BOOST_CHECK_CLOSE(box.north, 90, 0.001);
}
