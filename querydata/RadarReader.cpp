// ======================================================================
/*!
 * \brief Implementation of radar GeoTIFF / ODIM HDF5 -> querydata reading.
 */
// ======================================================================

#include "RadarReader.h"
#include "Hdf5File.h"
#include <boost/regex.hpp>
#include <gis/ProjInfo.h>
#include <gis/SpatialReference.h>
#include <macgyver/Exception.h>
#include <newbase/NFmiArea.h>
#include <newbase/NFmiDataIdent.h>
#include <newbase/NFmiEnumConverter.h>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiGrid.h>
#include <newbase/NFmiHPlaceDescriptor.h>
#include <newbase/NFmiLevel.h>
#include <newbase/NFmiLevelBag.h>
#include <newbase/NFmiLevelType.h>
#include <newbase/NFmiMetTime.h>
#include <newbase/NFmiParam.h>
#include <newbase/NFmiParamBag.h>
#include <newbase/NFmiParamDescriptor.h>
#include <newbase/NFmiParameterName.h>
#include <newbase/NFmiPoint.h>
#include <newbase/NFmiProducer.h>
#include <newbase/NFmiQueryData.h>
#include <newbase/NFmiQueryDataUtil.h>
#include <newbase/NFmiRect.h>
#include <newbase/NFmiString.h>
#include <newbase/NFmiTimeDescriptor.h>
#include <newbase/NFmiTimeList.h>
#include <newbase/NFmiVPlaceDescriptor.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cpl_error.h>
#include <ctime>
#include <gdal_priv.h>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
namespace
{
// ---------------------------------------------------------------------------
// The following decode helpers are lifted from qdless' GdalRasterSource so
// that we parse FMI radar GeoTIFFs exactly the way the interactive viewer does.
// ---------------------------------------------------------------------------

// Parse "YYYYMMDDhhmm[ss]" -> NFmiMetTime (UTC), or nullopt on failure.
std::optional<NFmiMetTime> parseUtcStamp(const std::string& s)
{
  if (s.size() < 12)
    return std::nullopt;
  try
  {
    short yy = static_cast<short>(std::stoi(s.substr(0, 4)));
    short mm = static_cast<short>(std::stoi(s.substr(4, 2)));
    short dd = static_cast<short>(std::stoi(s.substr(6, 2)));
    short h = static_cast<short>(std::stoi(s.substr(8, 2)));
    short mi = static_cast<short>(std::stoi(s.substr(10, 2)));
    short se = (s.size() >= 14) ? static_cast<short>(std::stoi(s.substr(12, 2))) : 0;
    // 1-minute time step so sub-hourly stamps are not snapped to the hour;
    // NearestMetTime hardcodes SetSec(0), so re-apply seconds afterwards.
    NFmiMetTime r(yy, mm, dd, h, mi, /*sec=*/0, /*timeStep=*/1);
    r.SetSec(se);
    return r;
  }
  catch (...)
  {
    return std::nullopt;
  }
}

NFmiMetTime parseTimeFromName(const std::string& filename)
{
  const std::string base = std::filesystem::path(filename).filename().string();
  // `<origin>_<validtime>_<product>` -> prefer the second (valid) stamp.
  static const boost::regex re2(R"(^(\d{12,14})_(\d{12,14})_)");
  boost::smatch m2;
  if (boost::regex_search(base, m2, re2))
    if (auto t = parseUtcStamp(m2[2]))
      return *t;
  static const boost::regex re(R"((\d{12,14}))");
  boost::smatch m;
  if (boost::regex_search(base, m, re))
    if (auto t = parseUtcStamp(m[1]))
      return *t;
  std::error_code ec;
  auto ftime = std::filesystem::last_write_time(filename, ec);
  if (ec)
    return NFmiMetTime();
  const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
  const auto t = std::chrono::system_clock::to_time_t(sctp);
  std::tm utc{};
  gmtime_r(&t, &utc);
  return NFmiMetTime(static_cast<short>(utc.tm_year + 1900),
                     static_cast<short>(utc.tm_mon + 1),
                     static_cast<short>(utc.tm_mday),
                     static_cast<short>(utc.tm_hour),
                     static_cast<short>(utc.tm_min),
                     static_cast<short>(utc.tm_sec));
}

std::string extractLabel(const std::string& filename)
{
  std::string base = std::filesystem::path(filename).stem().string();
  static const boost::regex re(R"(^(?:\d{12,14}_){1,2}(.*)$)");
  boost::smatch m;
  if (boost::regex_search(base, m, re))
    return m[1];
  return base;
}

struct MetaItem
{
  std::string value;
  std::string unit;
};

std::string unescapeXml(std::string s)
{
  static const std::pair<std::string, std::string> kEntities[] = {
      {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
  for (const auto& [from, to] : kEntities)
  {
    std::string::size_type pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos)
    {
      s.replace(pos, from.size(), to);
      pos += to.size();
    }
  }
  return s;
}

std::map<std::string, MetaItem> parseGdalMetadata(const std::string& xml)
{
  std::map<std::string, MetaItem> out;
  if (xml.empty())
    return out;
  static const boost::regex itemRe(R"(<Item\s+([^>]*?)>([^<]*)</Item>)", boost::regex::ECMAScript);
  static const boost::regex nameRe(R"x(name="([^"]*)")x");
  static const boost::regex unitRe(R"x(unit="([^"]*)")x");
  auto begin = boost::sregex_iterator(xml.begin(), xml.end(), itemRe);
  for (auto it = begin; it != boost::sregex_iterator(); ++it)
  {
    const std::string attrs = (*it)[1].str();
    const std::string value = unescapeXml((*it)[2].str());
    boost::smatch nm;
    if (!boost::regex_search(attrs, nm, nameRe))
      continue;
    MetaItem mi;
    mi.value = value;
    boost::smatch um;
    if (boost::regex_search(attrs, um, unitRe))
      mi.unit = um[1].str();
    out[nm[1].str()] = std::move(mi);
  }
  return out;
}

// NFmiEnumConverter's constructor builds the whole parameter enum<->name map,
// so it must never be constructed per call. Its lookups (ToEnum/ToString) never
// change state - they only read the maps built in the constructor (not marked
// const only for legacy reasons) - so a single process-wide instance is safe to
// share across threads. A function-local static builds it exactly once (C++11
// thread-safe init); thread_local would wastefully build one full map per thread.
NFmiEnumConverter& paramEnumConverter()
{
  static NFmiEnumConverter conv;
  return conv;
}

int quantityToParamId(const std::string& quantity)
{
  std::string q = quantity;
  std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) { return std::tolower(c); });
  if (q.find("precipitation accumulation") != std::string::npos ||
      q.find("precipitation amount") != std::string::npos ||
      q.find("rainfall accumulation") != std::string::npos)
    return kFmiPrecipitationAmount;
  if (q.find("precipitation rate") != std::string::npos ||
      q.find("rainfall rate") != std::string::npos ||
      q.find("precipitation intensity") != std::string::npos)
    return kFmiPrecipitationRate;
  // "corrected reflectivity" must be tested before the generic "reflectivity",
  // and maps to kFmiCorrectedReflectivity (126) to match the ODIM DBZH path;
  // otherwise GeoTIFF composites land on kFmiReflectivity (1103, uncorrected)
  // and WMS layers asking for CorrectedReflectivity find no data.
  if (q.find("corrected reflectivity") != std::string::npos)
    return kFmiCorrectedReflectivity;
  if (q.find("reflectivity") != std::string::npos)
    return kFmiReflectivity;
  if (q.find("echo top") != std::string::npos)
    return kFmiEchoTop;
  if (q.find("radial velocity") != std::string::npos)
    return kFmiRadialVelocity;
  return 0;
}

int labelToParamId(const std::string& label)
{
  if (label.find("rr1h") != std::string::npos || label.find("rr3h") != std::string::npos ||
      label.find("rr12h") != std::string::npos || label.find("rr24h") != std::string::npos ||
      label.find("rrate") != std::string::npos)
    return kFmiPrecipitationAmount;
  if (label.find("dbz") != std::string::npos || label.find("refl") != std::string::npos)
    return kFmiReflectivity;
  return 0;
}

// Resolve valid/origin time and parameter from the parsed header metadata.
// Shared by the full decoder and the header-only metadata reader so the two can
// never disagree about a frame's time or parameter.
struct RadarTimeParam
{
  NFmiMetTime validTime;
  NFmiMetTime originTime;
  int paramId = 0;
  std::string paramName;
};

RadarTimeParam resolveRadarTimeAndParam(const std::map<std::string, MetaItem>& meta,
                                        const std::string& forecastTimestamp,
                                        const std::string& timestamp,
                                        const std::string& odimQuantity,
                                        const std::filesystem::path& path)
{
  const std::string filename = path.string();

  // Valid time: Observation time -> ForecastTimestamp -> filename/mtime.
  std::optional<NFmiMetTime> vt;
  if (auto it = meta.find("Observation time"); it != meta.end())
    vt = parseUtcStamp(it->second.value);
  if (!vt)
    vt = parseUtcStamp(forecastTimestamp);
  RadarTimeParam out;
  out.validTime = vt ? *vt : parseTimeFromName(filename);

  // Origin time: ODIM Timestamp, or the first of two leading filename stamps,
  // else the valid time.
  out.originTime = out.validTime;
  if (auto ot = parseUtcStamp(timestamp))
    out.originTime = *ot;
  else
  {
    const std::string base = path.filename().string();
    static const boost::regex re2(R"(^(\d{12,14})_(\d{12,14})_)");
    boost::smatch m2;
    if (boost::regex_search(base, m2, re2))
      if (auto o = parseUtcStamp(m2[1]))
        out.originTime = *o;
  }

  // Parameter naming: Quantity -> ODIM quantity -> filename label -> enum.
  const std::string label = extractLabel(filename);
  if (auto it = meta.find("Quantity"); it != meta.end())
  {
    out.paramName = it->second.value;
    out.paramId = quantityToParamId(out.paramName);
  }
  else if (!odimQuantity.empty())
  {
    out.paramName = odimQuantity;
    out.paramId = quantityToParamId(odimQuantity);
  }
  else
  {
    out.paramId = labelToParamId(label);
    if (out.paramId == 0)
    {
      int id = paramEnumConverter().ToEnum(label.c_str());
      if (id != 0)
        out.paramId = id;
    }
    if (out.paramId != 0)
      out.paramName = paramEnumConverter().ToString(out.paramId);
    else
      out.paramName = label.empty() ? std::string{"RadarValue"} : label;
  }
  // Querydata needs a numeric parameter id; synthesize one if unresolved.
  if (out.paramId == 0)
    out.paramId = 1;

  return out;
}

struct Guard
{
  GDALDataset* p;
  ~Guard()
  {
    if (p != nullptr)
      GDALClose(p);
  }
  explicit Guard(GDALDataset* ds) : p(ds) {}
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

// The value in a metadata item, the first non-empty one of the keys
std::string gdalMetaItem(GDALDataset& ds, std::initializer_list<const char*> keys)
{
  for (const char* k : keys)
    if (const char* v = ds.GetMetadataItem(k); v != nullptr && *v != '\0')
      return v;
  return {};
}

// The projected area of a GeoTIFF from its geotransform
// Silences GDAL errors of this thread until the end of the scope, also when an exception is thrown
struct QuietGdalErrors
{
  QuietGdalErrors() { CPLPushErrorHandler(CPLQuietErrorHandler); }
  ~QuietGdalErrors() { CPLPopErrorHandler(); }
  QuietGdalErrors(const QuietGdalErrors&) = delete;
  QuietGdalErrors& operator=(const QuietGdalErrors&) = delete;
};

std::unique_ptr<NFmiArea> geotiffArea(GDALDataset* ds,
                                      std::size_t nx,
                                      std::size_t ny,
                                      const std::string& filename)
{
  double gt[6] = {};
  if (ds->GetGeoTransform(gt) != CE_None)
    throw Fmi::Exception(BCP, "Radar GeoTIFF has no geotransform: " + filename);
  if (std::abs(gt[2]) > 1e-9 || std::abs(gt[4]) > 1e-9)
    throw Fmi::Exception(BCP, "Rotated radar GeoTIFFs are not supported: " + filename);

  const double originX = gt[0];
  const double pixelW = gt[1];
  const double originY = gt[3];
  const double pixelH = gt[5];  // negative for north-up
  // The geotransform origin is the outer corner of the first pixel (pixel-is-area),
  // whereas a newbase grid is point-valued: the area corners are the centres of the
  // corner cells. Use pixel centres so the decoded grid keeps the raster's cell size
  // and is not shifted by half a pixel.
  const double x0 = originX + 0.5 * pixelW;
  const double y0 = originY + 0.5 * pixelH;
  const double x1 = originX + (static_cast<double>(nx) - 0.5) * pixelW;
  const double y1 = originY + (static_cast<double>(ny) - 0.5) * pixelH;
  const double minX = std::min(x0, x1);
  const double maxX = std::max(x0, x1);
  const double minY = std::min(y0, y1);
  const double maxY = std::max(y0, y1);

  const OGRSpatialReference* osr = ds->GetSpatialRef();
  OGRSpatialReference assumedWgs84;
  if (osr == nullptr)
  {
    const bool geographic = minX >= -360.0 && maxX <= 360.0 && minY >= -90.001 && maxY <= 90.001;
    if (!geographic)
      throw Fmi::Exception(
          BCP, "Radar GeoTIFF has no projection and a non-geographic extent: " + filename);
    assumedWgs84.SetWellKnownGeogCS("WGS84");
    assumedWgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    osr = &assumedWgs84;
  }

  Fmi::SpatialReference sr(*osr);
  // CreateFromBBox logs to stderr for latitudes PROJ rejects; silence it and
  // rely on the null check. For EPSG:3067 this yields a native
  // NFmiTransverseMercatorArea.
  std::unique_ptr<NFmiArea> area;
  {
    QuietGdalErrors quiet;
    area.reset(NFmiArea::CreateFromBBox(sr, NFmiPoint(minX, minY), NFmiPoint(maxX, maxY)));
  }
  if (!area)
    throw Fmi::Exception(BCP, "Failed to construct projection for radar GeoTIFF: " + filename);
  return area;
}

// Gain / offset / nodata / undetect of radar values
struct RadarScaling
{
  double gain = 1.0;
  double offset = 0.0;
  double nodata = 0.0;
  double undetect = 0.0;
  bool hasGain = false;
  bool hasOffset = false;
  bool hasNodata = false;
  bool hasUndetect = false;

  // nodata -> missing; undetect -> physical floor (gain*0+offset), matching h5toqd.
  float scale(double v) const
  {
    float out = kFloatMissing;
    if (hasNodata && v == nodata)
      out = kFloatMissing;
    else if (hasUndetect && v == undetect)
      out = static_cast<float>(offset);
    else
      out = static_cast<float>(gain * v + offset);
    return out;
  }
};

// Parse a double, setting the flag on success
void parseScalingValue(const std::string& value, double& out, bool& has)
{
  try
  {
    out = std::stod(value);
    has = true;
  }
  catch (...)
  {
  }
}

// Read the scaling first from GDAL_METADATA, then from ODIM metadata items and finally the
// nodata value from the band
RadarScaling readGeoTiffScaling(GDALDataset& ds, const std::map<std::string, MetaItem>& meta)
{
  RadarScaling sc;
  auto fetchDouble = [&](const char* key, double& out, bool& has)
  {
    auto it = meta.find(key);
    if (it != meta.end())
      parseScalingValue(it->second.value, out, has);
  };
  fetchDouble("Gain", sc.gain, sc.hasGain);
  fetchDouble("Offset", sc.offset, sc.hasOffset);
  fetchDouble("Nodata", sc.nodata, sc.hasNodata);
  fetchDouble("Undetect", sc.undetect, sc.hasUndetect);
  auto fetchMetaDouble = [&](std::initializer_list<const char*> keys, double& out, bool& has)
  {
    if (has)
      return;
    const std::string v = gdalMetaItem(ds, keys);
    if (!v.empty())
      parseScalingValue(v, out, has);
  };
  fetchMetaDouble({"dataset1_data1_what_gain", "what_gain"}, sc.gain, sc.hasGain);
  fetchMetaDouble({"dataset1_data1_what_offset", "what_offset"}, sc.offset, sc.hasOffset);
  fetchMetaDouble({"dataset1_data1_what_nodata", "what_nodata"}, sc.nodata, sc.hasNodata);
  fetchMetaDouble({"dataset1_data1_what_undetect", "what_undetect"}, sc.undetect, sc.hasUndetect);
  if (!sc.hasGain)
    sc.gain = 1.0;
  if (!sc.hasOffset)
    sc.offset = 0.0;
  if (!sc.hasNodata)
  {
    int has = 0;
    double v = ds.GetRasterBand(1)->GetNoDataValue(&has);
    if (has != 0)
    {
      sc.nodata = v;
      sc.hasNodata = true;
    }
  }
  return sc;
}

// ---------------------------------------------------------------------------

std::shared_ptr<NFmiQueryData> readGeoTiff(const std::filesystem::path& path)
{
  const std::string filename = path.string();

  Fmi::HDF5::ensureGdalRegistered();
  CPLErrorReset();
  auto* ds = static_cast<GDALDataset*>(GDALOpen(filename.c_str(), GA_ReadOnly));
  if (ds == nullptr)
    throw Fmi::Exception(BCP, "GDAL failed to open radar GeoTIFF: " + filename)
        .addParameter("GDAL error", CPLGetLastErrorMsg());
  Guard guard{ds};

  const auto nx = static_cast<std::size_t>(ds->GetRasterXSize());
  const auto ny = static_cast<std::size_t>(ds->GetRasterYSize());
  if (nx == 0 || ny == 0)
    throw Fmi::Exception(BCP, "Empty radar raster: " + filename);

  std::unique_ptr<NFmiArea> area = geotiffArea(ds, nx, ny, filename);

  // ODIM-style GDAL_METADATA XML blob (TIFF tag 42112).
  std::map<std::string, MetaItem> meta;
  if (const char* blob = ds->GetMetadataItem("GDAL_METADATA"))
    meta = parseGdalMetadata(blob);

  // Valid/origin time + parameter (shared with the header-only metadata reader).
  const std::string odimQuantity =
      gdalMetaItem(*ds, {"dataset1_data1_what_quantity", "what_quantity"});
  const RadarTimeParam tp = resolveRadarTimeAndParam(meta,
                                                     gdalMetaItem(*ds, {"ForecastTimestamp"}),
                                                     gdalMetaItem(*ds, {"Timestamp"}),
                                                     odimQuantity,
                                                     path);
  const NFmiMetTime validTime = tp.validTime;
  const NFmiMetTime originTime = tp.originTime;
  const int paramId = tp.paramId;
  const std::string& paramName = tp.paramName;

  // Gain / offset / nodata / undetect.
  const RadarScaling scaling = readGeoTiffScaling(*ds, meta);

  // Read the raster band as float (GDAL converts Byte / UInt16 uniformly).
  GDALRasterBand* band = ds->GetRasterBand(1);
  if (band == nullptr)
    throw Fmi::Exception(BCP, "Radar GeoTIFF has no raster band: " + filename);
  std::vector<float> raw(nx * ny);
  CPLErr err = band->RasterIO(GF_Read,
                              0,
                              0,
                              static_cast<int>(nx),
                              static_cast<int>(ny),
                              raw.data(),
                              static_cast<int>(nx),
                              static_cast<int>(ny),
                              GDT_Float32,
                              0,
                              0);
  if (err != CE_None)
    throw Fmi::Exception(BCP, "RasterIO failed for radar GeoTIFF: " + filename)
        .addParameter("GDAL error", CPLGetLastErrorMsg());

  // Build the querydata descriptors (single param / level / time).
  NFmiParam param(static_cast<unsigned long>(paramId), paramName);
  param.InterpolationMethod(kLinearly);
  NFmiParamBag pbag;
  pbag.Add(NFmiDataIdent(param));
  NFmiParamDescriptor pdesc(pbag);

  NFmiTimeList tlist;
  tlist.Add(new NFmiMetTime(validTime));
  NFmiTimeDescriptor tdesc(originTime, tlist);

  NFmiLevelBag lbag;
  lbag.AddLevel(NFmiLevel(kFmiAnyLevelType, 0));
  NFmiVPlaceDescriptor vdesc(lbag);

  NFmiGrid grid(area.get(), static_cast<unsigned long>(nx), static_cast<unsigned long>(ny));
  NFmiHPlaceDescriptor hdesc(grid);

  NFmiFastQueryInfo qi(pdesc, tdesc, hdesc, vdesc);
  std::shared_ptr<NFmiQueryData> data(NFmiQueryDataUtil::CreateEmptyData(qi));
  if (!data)
    throw Fmi::Exception(BCP, "Failed to allocate querydata for radar GeoTIFF: " + filename);

  NFmiFastQueryInfo info(data.get());
  info.SetProducer(NFmiProducer(1014, "RADAR"));
  info.FirstParam();
  info.FirstLevel();
  info.FirstTime();

  // Fill the grid. GDAL rows run north (row 0) to south; newbase grids are
  // bottom-left origin, so flip the row index. nodata -> missing; undetect ->
  // physical floor (gain*0+offset), matching h5toqd.
  std::size_t pos = 0;
  for (info.ResetLocation(); info.NextLocation(); ++pos)
  {
    const std::size_t i = pos % nx;
    const std::size_t j = pos / nx;
    const std::size_t srcRow = ny - 1 - j;
    const double v = raw[srcRow * nx + i];
    info.FloatValue(scaling.scale(v));
  }

  return data;
}

// ---------------------------------------------------------------------------
// ODIM HDF5 (Cartesian COMP / IMAGE / CVOL), following qdtools' h5toqd.
// ---------------------------------------------------------------------------

int operaQuantityToParamId(const std::string& product, const std::string& quantity)
{
  if (quantity == "DBZH" || quantity == "DBZHC")
    return kFmiCorrectedReflectivity;
  if (quantity == "TH" || quantity == "DBZ" || quantity == "DBZV")
    return kFmiReflectivity;
  if (quantity == "VRAD" || quantity == "VRADH" || quantity == "VRADV" || quantity == "VRADDH")
    return kFmiRadialVelocity;
  if (quantity == "WRAD" || quantity == "W")
    return kFmiSpectralWidth;
  if (quantity == "RATE")
    return kFmiPrecipitationRate;
  if (quantity == "ACRR")
    return kFmiPrecipitationAmount;
  if (quantity == "HGHT" || product == "ETOP")
    return kFmiEchoTop;
  return 0;
}

// The projected area of an ODIM file from its corner coordinates
std::unique_ptr<NFmiArea> odimArea(const Fmi::HDF5::Hdf5File& file,
                                   const std::string& projdef,
                                   const std::string& sphere)
{
  std::unique_ptr<NFmiArea> area;
  QuietGdalErrors quiet;
  if (!file.is_attribute<double>("/where", "LL_lon"))
  {
    // Latvian-style corners
    const auto LR_lon = file.get_attribute<double>("/where", "LR_lon");
    const auto LR_lat = file.get_attribute<double>("/where", "LR_lat");
    const auto UL_lon = file.get_attribute<double>("/where", "UL_lon");
    const auto UL_lat = file.get_attribute<double>("/where", "UL_lat");
    area.reset(NFmiArea::CreateFromReverseCorners(
        projdef, sphere, NFmiPoint(UL_lon, UL_lat), NFmiPoint(LR_lon, LR_lat)));
  }
  else
  {
    // FMI-style corners
    const auto LL_lon = file.get_attribute<double>("/where", "LL_lon");
    const auto LL_lat = file.get_attribute<double>("/where", "LL_lat");
    const auto UR_lon = file.get_attribute<double>("/where", "UR_lon");
    const auto UR_lat = file.get_attribute<double>("/where", "UR_lat");
    area.reset(NFmiArea::CreateFromCorners(
        projdef, sphere, NFmiPoint(LL_lon, LL_lat), NFmiPoint(UR_lon, UR_lat)));
  }
  return area;
}

// The valid and origin times of an ODIM file
void odimTimes(const Fmi::HDF5::Hdf5File& file, NFmiMetTime& validTime, NFmiMetTime& originTime)
{
  // Valid time: dataset end time, else the nominal /what time.
  std::optional<std::string> sd =
      file.get_optional_attribute<std::string>("/dataset1/what", "enddate");
  if (!sd)
    sd = file.get_optional_attribute<std::string>("/what", "date");
  std::optional<std::string> st =
      file.get_optional_attribute<std::string>("/dataset1/what", "endtime");
  if (!st)
    st = file.get_optional_attribute<std::string>("/what", "time");
  if (sd && st)
    if (auto t = parseUtcStamp(*sd + *st))
      validTime = *t;
  originTime = validTime;
  {
    auto od = file.get_optional_attribute<std::string>("/what", "date");
    auto ot = file.get_optional_attribute<std::string>("/what", "time");
    if (od && ot)
      if (auto t = parseUtcStamp(*od + *ot))
        originTime = *t;
  }
}

std::shared_ptr<NFmiQueryData> readOdim(const std::filesystem::path& path)
{
  Fmi::HDF5::Hdf5File file(path.string());

  const auto object = file.get_attribute<std::string>("/what", "object");
  if (object != "COMP" && object != "IMAGE" && object != "CVOL")
    throw Fmi::Exception(BCP,
                         "Only Cartesian ODIM (COMP/IMAGE/CVOL) is supported; got object=" +
                             object + ": " + path.string());

  // Projection + geographic corners (see h5toqd create_hdesc). projdef is the
  // target CRS, its inverse the lon/lat CRS the corners are given in.
  auto projdef = file.get_attribute<std::string>("/where", "projdef");
  Fmi::ProjInfo proj(projdef);
  proj.erase("x_0");
  proj.erase("y_0");
  projdef = proj.projStr();
  const std::string sphere = proj.inverseProjStr();

  const long xsize = file.get_attribute<long>("/where", "xsize");
  const long ysize = file.get_attribute<long>("/where", "ysize");

  std::unique_ptr<NFmiArea> area = odimArea(file, projdef, sphere);
  if (!area)
    throw Fmi::Exception(BCP, "Failed to construct projection for ODIM file: " + path.string());

  // Single Cartesian data slice. Numbered layout (/dataset1/data1, FMI Rack)
  // or unnumbered (/dataset1/data). read_dataset(group) resolves group/data,
  // and get_attribute_recursive walks up to /dataset1/what either way.
  std::string dpath = "/dataset1/data1";
  if (!file.is_group(dpath))
    dpath = "/dataset1";
  const auto product = file.get_attribute_recursive<std::string>(dpath, "what", "product");
  const auto quantity = file.get_attribute_recursive<std::string>(dpath, "what", "quantity");
  const std::optional<double> nodata =
      file.get_optional_attribute_recursive<double>(dpath, "what", "nodata");
  const std::optional<double> undetect =
      file.get_optional_attribute_recursive<double>(dpath, "what", "undetect");
  const std::optional<double> gain =
      file.get_optional_attribute_recursive<double>(dpath, "what", "gain");
  const std::optional<double> offset =
      file.get_optional_attribute_recursive<double>(dpath, "what", "offset");
  const double g = gain.value_or(1.0);
  const double o = offset.value_or(0.0);

  int paramId = operaQuantityToParamId(product, quantity);
  std::string paramName;
  if (paramId != 0)
  {
    paramName = paramEnumConverter().ToString(paramId);
  }
  else
  {
    paramId = 1;
    paramName = quantity.empty() ? std::string{"RadarValue"} : quantity;
  }

  NFmiMetTime validTime;
  NFmiMetTime originTime;
  odimTimes(file, validTime, originTime);

  const std::vector<int> values = file.read_dataset<int>(dpath);
  const auto nx = static_cast<std::size_t>(xsize);
  const auto ny = static_cast<std::size_t>(ysize);
  if (values.size() < nx * ny)
    throw Fmi::Exception(BCP, "ODIM dataset smaller than xsize*ysize: " + path.string());

  NFmiParam param(static_cast<unsigned long>(paramId), paramName);
  param.InterpolationMethod(kLinearly);
  NFmiParamBag pbag;
  pbag.Add(NFmiDataIdent(param));
  NFmiParamDescriptor pdesc(pbag);

  NFmiTimeList tlist;
  tlist.Add(new NFmiMetTime(validTime));
  NFmiTimeDescriptor tdesc(originTime, tlist);

  NFmiLevelBag lbag;
  lbag.AddLevel(NFmiLevel(kFmiAnyLevelType, 0));
  NFmiVPlaceDescriptor vdesc(lbag);

  NFmiGrid grid(area.get(), static_cast<unsigned long>(nx), static_cast<unsigned long>(ny));
  NFmiHPlaceDescriptor hdesc(grid);

  NFmiFastQueryInfo qi(pdesc, tdesc, hdesc, vdesc);
  std::shared_ptr<NFmiQueryData> data(NFmiQueryDataUtil::CreateEmptyData(qi));
  if (!data)
    throw Fmi::Exception(BCP, "Failed to allocate querydata for ODIM file: " + path.string());

  NFmiFastQueryInfo info(data.get());
  info.SetProducer(NFmiProducer(1014, "RADAR"));
  info.FirstParam();
  info.FirstLevel();
  info.FirstTime();

  // Same north-up -> bottom-up flip and nodata/undetect handling as GeoTIFF.
  std::size_t pos = 0;
  for (info.ResetLocation(); info.NextLocation(); ++pos)
  {
    const std::size_t i = pos % nx;
    const std::size_t j = pos / nx;
    const std::size_t srcRow = ny - 1 - j;
    const double v = values[srcRow * nx + i];
    float out = kFloatMissing;
    if (nodata && v == *nodata)
      out = kFloatMissing;
    else if (undetect && v == *undetect)
      out = static_cast<float>(o);
    else
      out = static_cast<float>(g * v + o);
    info.FloatValue(out);
  }

  return data;
}

// Header-only metadata for a GeoTIFF radar frame: dims, geotransform bbox, CRS,
// time and parameter — no RasterIO, so a whole source's time dimension can be
// built cheaply. Reuses the same time/parameter resolution as the full decoder.
RadarFrameInfo readGeoTiffMetadata(const std::filesystem::path& path)
{
  const std::string filename = path.string();
  Fmi::HDF5::ensureGdalRegistered();
  CPLErrorReset();
  auto* ds = static_cast<GDALDataset*>(GDALOpen(filename.c_str(), GA_ReadOnly));
  if (ds == nullptr)
    throw Fmi::Exception(BCP, "GDAL failed to open radar GeoTIFF: " + filename)
        .addParameter("GDAL error", CPLGetLastErrorMsg());
  Guard guard{ds};

  RadarFrameInfo info;
  info.nx = static_cast<std::size_t>(ds->GetRasterXSize());
  info.ny = static_cast<std::size_t>(ds->GetRasterYSize());

  double gt[6] = {};
  if (ds->GetGeoTransform(gt) == CE_None)
  {
    const double xa = gt[0];
    const double xb = gt[0] + static_cast<double>(info.nx) * gt[1];
    const double ya = gt[3];
    const double yb = gt[3] + static_cast<double>(info.ny) * gt[5];
    info.minX = std::min(xa, xb);
    info.maxX = std::max(xa, xb);
    info.minY = std::min(ya, yb);
    info.maxY = std::max(ya, yb);
  }

  if (const OGRSpatialReference* osr = ds->GetSpatialRef())
  {
    char* wkt = nullptr;
    if (osr->exportToWkt(&wkt) == OGRERR_NONE && wkt != nullptr)
      info.crsWKT = wkt;
    CPLFree(wkt);
  }

  std::map<std::string, MetaItem> meta;
  if (const char* blob = ds->GetMetadataItem("GDAL_METADATA"))
    meta = parseGdalMetadata(blob);
  auto metaItem = [&](std::initializer_list<const char*> keys) -> std::string
  {
    for (const char* k : keys)
      if (const char* v = ds->GetMetadataItem(k); v != nullptr && *v != '\0')
        return v;
    return {};
  };

  const std::string odimQuantity = metaItem({"dataset1_data1_what_quantity", "what_quantity"});
  const RadarTimeParam tp = resolveRadarTimeAndParam(
      meta, metaItem({"ForecastTimestamp"}), metaItem({"Timestamp"}), odimQuantity, path);
  info.validTime = tp.validTime;
  info.originTime = tp.originTime;
  info.paramId = tp.paramId;
  info.paramName = tp.paramName;
  return info;
}

}  // namespace

// ---------------------------------------------------------------------------

RadarFormat detectRadarFormat(const std::filesystem::path& path)
{
  std::string ext = path.extension().string();
  std::transform(
      ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  if (ext == ".tif" || ext == ".tiff")
    return RadarFormat::GeoTiff;
  if (ext == ".h5" || ext == ".hdf")
    return RadarFormat::Odim;
  if (ext == ".sqd")
    return RadarFormat::QueryData;
  return RadarFormat::QueryData;  // unknown -> treat as needing no conversion
}

std::shared_ptr<NFmiQueryData> readRadarFile(const std::filesystem::path& path, RadarFormat format)
{
  try
  {
    const RadarFormat fmt = (format == RadarFormat::Auto) ? detectRadarFormat(path) : format;
    switch (fmt)
    {
      case RadarFormat::GeoTiff:
        return readGeoTiff(path);
      case RadarFormat::Odim:
        return readOdim(path);
      case RadarFormat::QueryData:
      case RadarFormat::Auto:
      default:
        throw Fmi::Exception(BCP, "Not a radar raster file requiring conversion: " + path.string());
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Reading radar file failed: " + path.string());
  }
}

RadarFrameInfo readRadarMetadata(const std::filesystem::path& path, RadarFormat format)
{
  try
  {
    const RadarFormat fmt = (format == RadarFormat::Auto) ? detectRadarFormat(path) : format;
    switch (fmt)
    {
      case RadarFormat::GeoTiff:
        return readGeoTiffMetadata(path);
      case RadarFormat::Odim:
      {
        // TODO: read the ODIM /what + /where + first data /what groups header-only.
        // Interim: decode fully and extract the metadata (correct, not yet cheap).
        auto data = readOdim(path);
        NFmiFastQueryInfo qi(data.get());
        qi.FirstParam();
        qi.FirstLevel();
        qi.FirstTime();
        RadarFrameInfo info;
        info.validTime = qi.ValidTime();
        info.originTime = qi.OriginTime();
        info.paramId = qi.Param().GetParam()->GetIdent();
        info.paramName = qi.Param().GetParam()->GetName().CharPtr();
        if (qi.Grid() != nullptr)
        {
          info.nx = qi.Grid()->XNumber();
          info.ny = qi.Grid()->YNumber();
          if (const NFmiArea* area = qi.Grid()->Area())
          {
            info.crsWKT = area->WKT();
            const NFmiRect& r = area->WorldRect();
            info.minX = r.Left();
            info.maxX = r.Right();
            info.minY = std::min(r.Top(), r.Bottom());
            info.maxY = std::max(r.Top(), r.Bottom());
          }
        }
        return info;
      }
      case RadarFormat::QueryData:
      case RadarFormat::Auto:
      default:
        throw Fmi::Exception(BCP, "Not a radar raster file: " + path.string());
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Reading radar metadata failed: " + path.string());
  }
}

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet

// ======================================================================
