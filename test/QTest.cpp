#define BOOST_TEST_MODULE QTest
#include "../querydata/Model.h"
#include "../querydata/ParameterOptions.h"
#include "../querydata/Q.h"
#include <boost/test/included/unit_test.hpp>
#include <macgyver/LocalDateTime.h>
#include <macgyver/TimeFormatter.h>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiLatLonArea.h>
#include <newbase/NFmiQueryData.h>
#include <newbase/NFmiQueryDataUtil.h>
#include <newbase/NFmiTimeList.h>
#include <spine/Location.h>
#include <spine/Parameter.h>
#include <filesystem>
#include <locale>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

using namespace SmartMet::Engine::Querydata;
using namespace SmartMet;

namespace
{
// A latlon grid with one degree spacing: longitudes 20...30, latitudes 60...65. All values
// are missing.

std::shared_ptr<NFmiQueryData> make_data(const std::vector<FmiParameterName>& params,
                                         const std::vector<NFmiMetTime>& times)
{
  NFmiParamBag pbag;
  for (auto param : params)
    pbag.Add(NFmiDataIdent(NFmiParam(param, "test", kFloatMissing, kFloatMissing, kFloatMissing,
                                     kFloatMissing, "%.1f", kLinearly)));

  NFmiTimeList tlist;
  for (const auto& t : times)
    tlist.Add(new NFmiMetTime(t));

  NFmiLatLonArea area(NFmiPoint(20, 60), NFmiPoint(30, 65));
  NFmiGrid grid(&area, 11, 6);

  NFmiParamDescriptor pdesc(pbag);
  NFmiTimeDescriptor tdesc(times.front(), tlist);
  NFmiHPlaceDescriptor hdesc(grid);
  NFmiVPlaceDescriptor vdesc;
  NFmiQueryInfo info(pdesc, tdesc, hdesc, vdesc);

  return std::shared_ptr<NFmiQueryData>(NFmiQueryDataUtil::CreateEmptyData(info));
}

// Set the value of all grid points and times, or of one grid point (longitude and latitude are
// grid coordinates) at all times

void fill(NFmiQueryData& data, FmiParameterName param, float value, int lon = -1, int lat = -1)
{
  NFmiFastQueryInfo qi(&data);
  BOOST_REQUIRE(qi.Param(param));
  qi.First();
  BOOST_REQUIRE(qi.Param(param));
  for (qi.ResetTime(); qi.NextTime();)
    for (qi.ResetLocation(); qi.NextLocation();)
    {
      auto p = qi.LatLon();
      if (lon < 0 || (std::lround(p.X()) == lon && std::lround(p.Y()) == lat))
        qi.FloatValue(value);
    }
}

// Models with the climatology or the partial grid setting can only be made from a file

struct TemporaryFile
{
  std::filesystem::path path;

  explicit TemporaryFile(const NFmiQueryData& data)
      : path(std::filesystem::temp_directory_path() /
             ("smartmet_qtest_" + std::to_string(getpid()) + ".sqd"))
  {
    data.Write(path.string());
  }
  ~TemporaryFile()
  {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

TS::Value get_value(const Q& q,
                    const Spine::Parameter& param,
                    double lon,
                    double lat,
                    const Fmi::DateTime& t)
{
  const Producer producer = "test";
  const Spine::Location loc(lon, lat);
  const std::string empty;
  const std::string lang = "fi";
  const std::string zone = "UTC";
  const std::locale locale;
  const bool nearest = false;
  NFmiPoint lastpoint;
  std::unique_ptr<Fmi::TimeFormatter> formatter(Fmi::TimeFormatter::create("iso"));

  ParameterOptions opt(param, producer, loc, empty, empty, *formatter, empty, lang, locale, zone,
                       nearest, 0, lastpoint);

  return q->value(opt, Fmi::LocalDateTime(t, Fmi::TimeZonePtr::utc));
}
}  // namespace

// Snow1h must be the value in the data when the data has the parameter. The result of the test
// for the existence of the parameter was returned instead, hence the value was always 1.

BOOST_AUTO_TEST_CASE(snow1h_is_read_from_the_data)
{
  NFmiMetTime t(2024, 1, 15, 12, 0, 0);
  auto data = make_data({kFmiSnow1h, kFmiTemperature}, {t});
  fill(*data, kFmiSnow1h, 2.5);
  fill(*data, kFmiTemperature, -5);

  Q q = std::make_shared<QImpl>(Model::create(data, 1234));

  Spine::Parameter param("Snow1h", Spine::Parameter::Type::DataDerived, kFmiSnow1h);
  auto value =
      get_value(q, param, 25, 62, Fmi::DateTime(Fmi::Date(2024, 1, 15), Fmi::Hours(12)));

  auto* dvalue = std::get_if<double>(&value);
  BOOST_REQUIRE_MESSAGE(dvalue != nullptr, "Snow1h is not a floating point value");
  BOOST_CHECK_CLOSE(*dvalue, 2.5, 0.001);
}

// A climatology with an origin time in a leap year divisible by 400 has data for February 29th.
// The 29th was changed to the 28th since 2000 was not considered a leap year.

BOOST_AUTO_TEST_CASE(climatology_of_year_2000_has_leap_day)
{
  auto data = make_data({kFmiTemperature},
                        {NFmiMetTime(2000, 2, 28, 12, 0, 0),
                         NFmiMetTime(2000, 2, 29, 12, 0, 0),
                         NFmiMetTime(2000, 3, 1, 12, 0, 0)});
  {
    NFmiFastQueryInfo qi(data.get());
    qi.First();
    float value = 28;
    for (qi.ResetTime(); qi.NextTime(); value += 1)
      for (qi.ResetLocation(); qi.NextLocation();)
        qi.FloatValue(value);  // 28, 29, 30
  }
  TemporaryFile file(*data);

  auto model =
      Model::create(file.path, "test", "surface", true, true, false, false, 3600, 600, false);
  Q q = std::make_shared<QImpl>(model);

  Spine::Parameter param("Temperature", Spine::Parameter::Type::Data, kFmiTemperature);
  auto value = get_value(q, param, 25, 62, Fmi::DateTime(Fmi::Date(2024, 2, 29), Fmi::Hours(12)));

  auto* dvalue = std::get_if<double>(&value);
  BOOST_REQUIRE_MESSAGE(dvalue != nullptr, "Temperature is not a floating point value");
  BOOST_CHECK_CLOSE(*dvalue, 29.0, 0.001);
}

// The nearest valid point is searched in both directions from the nearest grid point. The search
// ended in both directions when the point on the western side was too far, even though the
// point on the eastern side was within the search radius.

BOOST_AUTO_TEST_CASE(valid_point_is_searched_on_both_sides)
{
  NFmiMetTime t(2024, 1, 15, 12, 0, 0);
  auto data = make_data({kFmiTemperature}, {t});
  fill(*data, kFmiTemperature, 5, 26, 62);
  TemporaryFile file(*data);

  auto model =
      Model::create(file.path, "test", "surface", false, false, false, false, 3600, 600, false);

  // The nearest grid point 25,62 has no data. 24,62 is about 73 km away, 26,62 about 31 km.
  auto p = model->validPoint(NFmiPoint(25.4, 62), 50, t);
  BOOST_CHECK_CLOSE(p.X(), 26.0, 0.001);
  BOOST_CHECK_CLOSE(p.Y(), 62.0, 0.001);

  // And the same in the north-south direction: 25,61 is about 155 km away, 25,63 about 67 km
  auto data2 = make_data({kFmiTemperature}, {t});
  fill(*data2, kFmiTemperature, 5, 25, 63);
  TemporaryFile file2(*data2);
  auto model2 =
      Model::create(file2.path, "test", "surface", false, false, false, false, 3600, 600, false);
  p = model2->validPoint(NFmiPoint(25, 62.4), 100, t);
  BOOST_CHECK_CLOSE(p.X(), 25.0, 0.001);
  BOOST_CHECK_CLOSE(p.Y(), 63.0, 0.001);
}

// A sample contains only the parameter sampled, hence samples of different parameters must have
// different hash values. The parameter was not part of the hash.

BOOST_AUTO_TEST_CASE(samples_of_different_parameters_have_different_hashes)
{
  NFmiMetTime t(2024, 1, 15, 12, 0, 0);
  auto data = make_data({kFmiTemperature, kFmiPressure}, {t});
  fill(*data, kFmiTemperature, -5);
  fill(*data, kFmiPressure, 1000);

  Q q = std::make_shared<QImpl>(Model::create(data, 1234));

  Spine::Parameter temperature("Temperature", Spine::Parameter::Type::Data, kFmiTemperature);
  Spine::Parameter pressure("Pressure", Spine::Parameter::Type::Data, kFmiPressure);
  Fmi::DateTime time(Fmi::Date(2024, 1, 15), Fmi::Hours(12));
  Fmi::SpatialReference crs("WGS84");

  auto q1 = q->sample(temperature, time, crs, 21, 61, 29, 64, 50);
  auto q2 = q->sample(pressure, time, crs, 21, 61, 29, 64, 50);
  BOOST_CHECK_NE(hash_value(q1), hash_value(q2));
}
