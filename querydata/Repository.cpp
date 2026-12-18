// ======================================================================
/*!
 * \brief Model repository
 */
// ======================================================================

#include "Repository.h"
#include "MetaQueryFilters.h"
#include "MetaQueryOptions.h"
#include <boost/algorithm/string/join.hpp>
#include <boost/numeric/conversion/cast.hpp>
#include <boost/tuple/tuple.hpp>
#include <macgyver/Cancellation.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TimeFormatter.h>
#include <newbase/NFmiArea.h>
#include <newbase/NFmiDataIdent.h>
#include <newbase/NFmiEnumConverter.h>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiLevel.h>
#include <newbase/NFmiMetTime.h>
#include <newbase/NFmiParameterName.h>
#include <newbase/NFmiPoint.h>
#include <newbase/NFmiString.h>
#include <spine/TableFormatter.h>
#include <timeseries/ParameterFactory.h>
#include <algorithm>
#include <cassert>
#include <iostream>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
namespace
{
const Repository::SharedModels gNoModels;  // empty global so we can return a reference to it

// ----------------------------------------------------------------------
/*!
 * \brief Construct a Q from the selected models
 *
 * A single model is given to the single model constructor, since a view over one
 * model is not equivalent to the model itself: the hash values differ.
 */
// ----------------------------------------------------------------------

Q make_q(const Repository::Selection& theSelection)
{
  if (theSelection.single)
    return std::make_shared<QImpl>(theSelection.models.front());

  return std::make_shared<QImpl>(theSelection.models);
}

// ----------------------------------------------------------------------
/*!
 * \brief Hash value and expiration time of the selected models
 *
 * The hash values must match the ones the constructors of QImpl calculate, and
 * the expiration time must match QImpl::expirationTime().
 */
// ----------------------------------------------------------------------

ModelHashValue hash_of(const Repository::Selection& theSelection)
{
  ModelHashValue ret;

  if (theSelection.models.empty())
    throw Fmi::Exception(BCP, "Cannot hash an empty selection of models");

  if (theSelection.single)
    ret.hash = hash_value(theSelection.models.front());
  else
    ret.hash = hash_value(theSelection.models);

  ret.expirationTime = theSelection.models.front()->expirationTime();
  for (std::size_t i = 1; i < theSelection.models.size(); i++)
    ret.expirationTime = std::max(ret.expirationTime, theSelection.models[i]->expirationTime());

  return ret;
}

bool latest_model_age_ok(const Repository::SharedModels& time_models, unsigned int max_latest_age)
{
  if (time_models.empty())
    return false;
  if (max_latest_age == 0)
    return true;

  auto now = Fmi::SecondClock::universal_time();

  auto time_limit = now - Fmi::Seconds(max_latest_age);

  for (auto time_model = time_models.begin(), end = time_models.end(); time_model != end;)
  {
    if (time_model->second->modificationTime() >= time_limit)
      return true;
    time_model++;
  }

  return false;
}

// Boost time_period is null if the duration is null, hence the intersects method does not work as
// we want
bool periods_overlap(const Fmi::TimePeriod& period1, const Fmi::TimePeriod& period2)
{
  const auto& t1 = period1.begin();
  const auto& t2 = period1.end();
  const auto& T1 = period2.begin();
  const auto& T2 = period2.end();

  if (T1 > t2)
    return false;
  if (t1 > T2)
    return false;
  return true;
}

// ----------------------------------------------------------------------
/*!
 * \brief Match leveltypes
 *
 * Leveltype is OK if desired type is the same, or the desired
 * type is "" implying first match is OK.
 *
 */
// ----------------------------------------------------------------------

bool leveltype_ok(const std::string& modeltype, const std::string& wantedtype)
{
  try
  {
    if (wantedtype.empty())
      return true;
    return (modeltype == wantedtype);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// Get the parameter names (or numbers if unnamed) and descriptions of the querydata
void get_parameter_names(NFmiFastQueryInfo& qi,
                         std::list<std::string>& params,
                         std::list<std::string>& descriptions)
{
  for (qi.ResetParam(); qi.NextParam(false);)
  {
    int paramID = boost::numeric_cast<int>(qi.Param().GetParamIdent());
    std::string paramName = TimeSeries::ParameterFactory::instance().name(paramID);
    if (!paramName.empty())
      params.push_back(paramName);
    else
      params.emplace_back(Fmi::to_string(paramID));

    descriptions.emplace_back(qi.Param().GetParamName().CharPtr());
  }
}

// Get the available level values of the querydata, "-" for missing values
std::list<std::string> get_level_names(NFmiFastQueryInfo& qi)
{
  std::list<std::string> levels;
  for (qi.ResetLevel(); qi.NextLevel();)
  {
    float level = qi.Level()->LevelValue();
    if (level != kFloatMissing)
      levels.emplace_back(Fmi::to_string(level));
    else
      levels.emplace_back("-");
  }
  return levels;
}

// Get the projection of the querydata as WKT or a PROJ string, "nan" if there is none
std::string get_projection_text(const NFmiFastQueryInfo& qi, const std::string& projectionFormat)
{
  if (qi.Area() == nullptr)
    return "nan";
  if (projectionFormat == "wkt")
    return qi.Area()->WKT();
  return qi.Area()->ProjStr();
}

}  // namespace

// ----------------------------------------------------------------------
/*!
 * \brief Add a new producer configuration
 */
// ----------------------------------------------------------------------

void Repository::add(const ProducerConfig& config)
{
  try
  {
    itsProducerConfigs.insert(ProducerConfigs::value_type(config.producer, config));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Add a new model for the given producer
 */
// ----------------------------------------------------------------------

void Repository::add(const Producer& producer, const SharedModel& model)
{
  try
  {
    if (itsVerbose)
    {
      std::cout << Fmi::SecondClock::local_time() << " [qengine] Adding " << model->path()
                << " with hash value " << hash_value(*model) << '\n';
    }

    auto producer_model = itsProducers.find(producer);

    // Establish the model map for the producer

    bool ok = false;
    if (producer_model == itsProducers.end())
    {
      // Insert an empty map of models for a new producer
      std::tie(producer_model, ok) =
          itsProducers.insert(Producers::value_type(producer, SharedModels()));

      if (!ok)
        throw Fmi::Exception(BCP, "Failed to add new model for producer '" + producer + "'!");
    }

    assert(producer_model != itsProducers.end());  // To silence static analysis warning

    // And insert the model for the producer

    SharedModels& models = producer_model->second;

    SharedModels::iterator iter;

    boost::tie(iter, ok) = models.insert(std::make_pair(model->originTime(), model));

    if (!ok)
    {
      // The origin time must have matched. Choose the data with the
      // newer modification time.

      if (model->modificationTime() > iter->second->modificationTime())
      {
#if 0
        std::cerr << "QEngine: Replacing "
            << iter->second->path()
            << " by "
            << model->path()
                  << " due to later modification time\n";
#endif
        // Replace old data with new one
        iter->second = model;
      }
      else
      {
        // This could happen for example during start up when newer data is read
        // before older data - we just ignore the old data
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get available origin times for the producer
 */
// ----------------------------------------------------------------------

OriginTimes Repository::originTimes(const Producer& producer) const
{
  try
  {
    OriginTimes times;

    const auto it = itsProducers.find(producer);
    if (it != itsProducers.end())
    {
      const SharedModels& models = it->second;

      for (const auto& time_model : models)
      {
        times.insert(time_model.first);
      }
    }
    return times;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Test if the producer name is known as done in get()
 */
// ----------------------------------------------------------------------

bool Repository::hasProducer(const Producer& producer) const
{
  try
  {
    const auto pos = itsProducerConfigs.find(producer);
    if (pos != itsProducerConfigs.end())
      return true;

    // Check aliases

    return std::any_of(itsProducerConfigs.cbegin(),
                       itsProducerConfigs.cend(),
                       [&producer](const ProducerConfigs::value_type& prod_config)
                       {
                         const auto& aliases = prod_config.second.aliases;
                         return (aliases.find(producer) != aliases.end());
                       });
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Find named producer, possibly based on an alias
 */
// ----------------------------------------------------------------------

const Repository::SharedModels& Repository::findProducer(const std::string& producer) const
{
  auto producer_model = itsProducers.find(producer);
  if (producer_model != itsProducers.end())
    return producer_model->second;

  // Search aliases

  for (const auto& config : itsProducerConfigs)
  {
    const auto& aliases = config.second.aliases;
    auto pos = aliases.find(producer);
    if (pos != aliases.end())
    {
      producer_model = itsProducers.find(config.second.producer);
      break;
    }
  }

  if (producer_model != itsProducers.end())
    return producer_model->second;

  return gNoModels;
}

// ----------------------------------------------------------------------
/*!
 * \brief Find the configuration of the named producer, possibly based on an alias
 *
 * Returns a null pointer if the producer is not known.
 */
// ----------------------------------------------------------------------

const ProducerConfig* Repository::findProducerConfig(const std::string& producer) const
{
  const auto pos = itsProducerConfigs.find(producer);
  if (pos != itsProducerConfigs.end())
    return &pos->second;

  // Search aliases as in findProducer

  for (const auto& config : itsProducerConfigs)
  {
    const auto& aliases = config.second.aliases;
    if (aliases.find(producer) != aliases.end())
      return &config.second;
  }

  return nullptr;
}

// ----------------------------------------------------------------------
/*!
 * \brief Get newest data for the given producer
 */
// ----------------------------------------------------------------------

Repository::Selection Repository::select(const Producer& producer) const
{
  try
  {
    // If the data is multifile select all of them instead of just the latest file
    const auto* prod_config = findProducerConfig(producer);
    if (prod_config != nullptr && prod_config->ismultifile)
      return selectAll(producer);

    // Select the latest model only

    const auto& models = findProducer(producer);

    if (models.empty())
    {
      throw Fmi::Exception(BCP,
                           "Repository get: No data available for producer '" + producer + "'!")
          .disableStackTrace();
    }

    // newest origintime is at the end
    auto last = --models.end();

    return {{last->second}, true};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Q Repository::get(const Producer& producer) const
{
  try
  {
    return make_q(select(producer));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get data for the given producer with given origintime
 */
// ----------------------------------------------------------------------

Repository::Selection Repository::select(const Producer& producer,
                                         const OriginTime& origintime) const
{
  try
  {
    const auto& models = findProducer(producer);

    if (models.empty())
    {
      throw Fmi::Exception(BCP,
                           "Repository get: No data available for producer '" + producer + "'!")
          .disableStackTrace();
    }

    if (origintime.is_pos_infinity())
    {
      // newest origintime is at the end
      auto iter = --models.end();
      return {{iter->second}, true};
    }
    if (origintime.is_neg_infinity())
    {
      // oldest origintime is at the beginning
      auto iter = models.begin();
      return {{iter->second}, true};
    }

    auto iter = models.find(origintime);
    if (iter != models.end())
      return {{iter->second}, true};

    throw Fmi::Exception(BCP,
                         "Repository get: No data available for producer '" + producer +
                             "' with origintime == " + to_simple_string(origintime))
        .disableStackTrace();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Q Repository::get(const Producer& producer, const OriginTime& origintime) const
{
  try
  {
    return make_q(select(producer, origintime));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get all data for the given time period
 */
// ----------------------------------------------------------------------

Repository::Selection Repository::selectAll(const Producer& producer) const
{
  try
  {
    // Find the models
    const auto& models = findProducer(producer);

    if (models.empty())
    {
      throw Fmi::Exception(
          BCP, "Repository getPeriod: No data available for producer '" + producer + "'")
          .disableStackTrace();
    }

    // Collect datas with similar grids only

    std::vector<SharedModel> okmodels;
    std::optional<std::size_t> hash;

    for (const auto& otime_model : models)
    {
      auto tmphash = otime_model.second->gridHashValue();
      if (hash && *hash != tmphash)
        okmodels.clear();
      okmodels.push_back(otime_model.second);
      hash = tmphash;
    }

    return {okmodels, false};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Q Repository::getAll(const Producer& producer) const
{
  try
  {
    return make_q(selectAll(producer));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get the data for the given valid time period
 */
// ----------------------------------------------------------------------

Repository::Selection Repository::select(const Producer& producer,
                                         const Fmi::TimePeriod& timeperiod) const
{
  try
  {
    // If the data is not a multifile ignore the timeperiod parameter
    const auto* prod_config = findProducerConfig(producer);
    if (prod_config != nullptr && !prod_config->ismultifile)
      return select(producer);

    // Find the models
    const auto& models = findProducer(producer);

    if (models.empty())
    {
      throw Fmi::Exception(
          BCP, "Repository getPeriod: No data available for producer '" + producer + "'")
          .disableStackTrace();
    }

    // Construct a vector of datas with similar grids only and which cover the given time period

    std::vector<SharedModel> okmodels;
    std::optional<std::size_t> hash;

    for (const auto& otime_model : models)
    {
      // Now check if the model overlaps the desired time period
      auto validtimes = otime_model.second->validTimes();
      auto period = Fmi::TimePeriod(validtimes->front(), validtimes->back());

      if (periods_overlap(period, timeperiod))
      {
        // Check if we need to interrupt the multfile due to grid changes and start a new one
        auto tmphash = otime_model.second->gridHashValue();
        if (hash && *hash != tmphash)
          okmodels.clear();

        okmodels.push_back(otime_model.second);
        hash = tmphash;
      }
    }

    if (okmodels.empty())
      return selectAll(producer);  // Attempt to interpolate instead

    return {okmodels, false};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Q Repository::get(const Producer& producer, const Fmi::TimePeriod& timeperiod) const
{
  try
  {
    return make_q(select(producer, timeperiod));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Get the hash value and the expiration time of the data
 *
 * The hash value is the one hash_value(get(...)) would return, but no Q is
 * constructed: constructing one takes an NFmiFastQueryInfo from the pool of the
 * model, and for large models that is several microseconds of work for a value
 * which is already known. Only the identity of the data is needed when the WMS
 * plugin calculates the ETag of a product.
 */
// ----------------------------------------------------------------------

ModelHashValue Repository::getModelHashValue(const Producer& producer) const
{
  try
  {
    return hash_of(select(producer));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

ModelHashValue Repository::getModelHashValue(const Producer& producer,
                                             const OriginTime& origintime) const
{
  try
  {
    return hash_of(select(producer, origintime));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

ModelHashValue Repository::getModelHashValue(const Producer& producer,
                                             const Fmi::TimePeriod& timeperiod) const
{
  try
  {
    return hash_of(select(producer, timeperiod));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Remove the specified model
 *
 * Removing a file which is not loaded is not an error: the model may
 * already have been expired (max_age), dropped by resize (number_to_keep)
 * or never loaded at all. Throwing here used to make the directory
 * monitor callback fail permanently for the producer, since the monitor
 * retries the same failed change set on every scan.
 */
// ----------------------------------------------------------------------

std::vector<SharedModel> Repository::remove(const Producer& producer,
                                            const std::filesystem::path& path)
{
  try
  {
    std::vector<SharedModel> removed;
    auto producer_model = itsProducers.find(producer);

    if (producer_model == itsProducers.end())
      return removed;

    SharedModels& models = producer_model->second;

    for (auto time_model = models.begin(), end = models.end(); time_model != end; ++time_model)
    {
      if (time_model->second->path() == path)
      {
        if (itsVerbose)
          std::cout << Fmi::SecondClock::local_time() << " [qengine] Deleting "
                    << time_model->second->path() << '\n';
        time_model->second->uncache();  // uncache validpoints
        removed.push_back(time_model->second);
        models.erase(time_model);
        break;
      }
    }
    return removed;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Resize producer
 */
// ----------------------------------------------------------------------

std::vector<SharedModel> Repository::resize(const Producer& producer, std::size_t limit)
{
  try
  {
    std::vector<SharedModel> removed;
    auto producer_model = itsProducers.find(producer);

    if (producer_model == itsProducers.end())
      throw Fmi::Exception(BCP,
                           "Repository resize: no data available for producer '" + producer + "'")
          .disableStackTrace();

    SharedModels& models = producer_model->second;

    // Usually only the oldest (1) file is deleted, so
    // the speed of this erase loop is of no concern.
    // Typically we load a new file, and then delete
    // the oldest one. During the startup phase we may
    // have multiple deletions, but that is to be expected,
    // since we have to scan all the files for their origintimes.

    while (models.size() > limit)
    {
      if (itsVerbose)
        std::cout << Fmi::SecondClock::local_time() << " [qengine] Resize removal of "
                  << models.begin()->second->path() << '\n';

      // the oldest file is the one first sorted by origintime
      models.begin()->second->uncache();  // uncache validpoints
      removed.push_back(models.begin()->second);
      models.erase(models.begin());  // and erase the model
    }
    return removed;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Expire too old models
 */
// ----------------------------------------------------------------------

std::vector<SharedModel> Repository::expire(const Producer& producer, std::size_t max_age)
{
  std::vector<SharedModel> removed;
  // max_age is in seconds, and 0 implies no limit exists

  if (max_age == 0)
    return removed;

  auto now = Fmi::SecondClock::universal_time();
  auto time_limit = now - Fmi::Seconds(max_age);

  try
  {
    auto producer_model = itsProducers.find(producer);

    if (producer_model == itsProducers.end())
      return removed;

    SharedModels& models = producer_model->second;

    if (models.empty())
      return removed;

    for (auto time_model = models.begin(), end = models.end(); time_model != end;)
    {
      if (time_model->second->modificationTime() >= time_limit)
        ++time_model;
      else
      {
        if (itsVerbose)
          std::cout << Fmi::SecondClock::local_time() << " [qengine] Expiring "
                    << time_model->second->path() << '\n';
        time_model->second->uncache();  // uncache validpoints
        removed.push_back(time_model->second);
        models.erase(time_model++);
      }
    }
    return removed;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Expiring model failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Test whether the latest model age is acceptable and the models contain the point
 *
 * The data maxdistance is used if allowed and it is set.
 */
// ----------------------------------------------------------------------

bool Repository::acceptsPoint(const SharedModels& models,
                              const ProducerConfig& conf,
                              double lon,
                              double lat,
                              double maxdist,
                              bool usedatamaxdist,
                              const std::string& leveltype,
                              bool checkLatestModelAge)
{
  // Use data maxdistance if allowed and it is set
  double chosenmaxdist = (usedatamaxdist && conf.maxdistance > 0 ? conf.maxdistance : maxdist);

  if (checkLatestModelAge && !latest_model_age_ok(models, conf.max_latest_age))
    return false;

  return contains(models, lon, lat, chosenmaxdist, leveltype);
}

// ----------------------------------------------------------------------
/*!
 * \brief Find the model containing the given point
 */
// ----------------------------------------------------------------------

Producer Repository::find(const ProducerList& producerlist,
                          const ProducerList& producerorder,
                          double lon,
                          double lat,
                          double maxdist,
                          bool usedatamaxdist,
                          const std::string& leveltype,
                          bool checkLatestModelAge /* = false*/) const
{
  try
  {
    for (const Producer& producer : producerlist)
    {
      // Try primary names first
      const auto producer_model = itsProducers.find(producer);

      if (producer_model != itsProducers.end())
      {
        const auto prod_config = itsProducerConfigs.find(producer);
        if (acceptsPoint(producer_model->second,
                         prod_config->second,
                         lon,
                         lat,
                         maxdist,
                         usedatamaxdist,
                         leveltype,
                         checkLatestModelAge))
          return producer;
      }
    }

    // Try aliases next in the given order

    for (const Producer& producer : producerorder)
    {
      const auto prod_config = itsProducerConfigs.find(producer);
      if (prod_config == itsProducerConfigs.end())
        continue;

      const auto& aliases = prod_config->second.aliases;

      for (const Producer& alias : producerlist)
      {
        if (aliases.find(alias) == aliases.end())
          continue;

        const auto producer_model = itsProducers.find(producer);
        if (producer_model != itsProducers.end() && acceptsPoint(producer_model->second,
                                                                 prod_config->second,
                                                                 lon,
                                                                 lat,
                                                                 maxdist,
                                                                 usedatamaxdist,
                                                                 leveltype,
                                                                 checkLatestModelAge))
          return producer;
      }
    }

    return {};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Repository::ContentTable Repository::getProducerInfo(const ProducerList& producerlist,
                                                     const std::string& timeFormat) const
{
  try
  {
    std::unique_ptr<Spine::Table> resultTable(new Spine::Table);

    resultTable->setTitle("Querydata producer information");

    static Spine::TableFormatter::Names headers{"#",
                                                "Producer",
                                                "LastScanTime",
                                                "NextScanTime",
                                                "DataLoadTime",
                                                "NumberOfLoadedFiles",
                                                "aliases",
                                                "directory",
                                                "pattern",
                                                "forecast",
                                                "climatology",
                                                "fullgrid",
                                                "staticgrid",
                                                "mmap",
                                                "type",
                                                "leveltype",
                                                "relative_uv",
                                                "refresh_interval_secs",
                                                "number_to_keep",
                                                "update_interval",
                                                "minimum_expires",
                                                "max_age",
                                                "maxdistance"};

    std::unique_ptr<Fmi::TimeFormatter> timeFormatter(Fmi::TimeFormatter::create(timeFormat));

    unsigned int row = 0;
    for (const auto& producer : producerlist)
    {
      Fmi::check_cancelled();

      if (producer.empty() || itsProducerConfigs.find(producer) == itsProducerConfigs.end())
        continue;

      const ProducerConfig thisConfig = itsProducerConfigs.find(producer)->second;

      int column = 0;

      // Row number
      resultTable->set(column, row, Fmi::to_string(row + 1));
      ++column;

      // Producer
      resultTable->set(column, row, producer);
      ++column;

      if (itsProducerStatus.find(producer) != itsProducerStatus.end())
      {
        const ProducerStatus& status = itsProducerStatus.at(producer);

        // Latest scan time
        resultTable->set(column, row, timeFormatter->format(status.latest_scan_time));
        ++column;

        // Next scan time
        resultTable->set(column, row, timeFormatter->format(status.next_scan_time));
        ++column;

        // Latest data load time
        resultTable->set(column, row, timeFormatter->format(status.latest_data_load_time));
        ++column;

        // Number of loaded files
        resultTable->set(column, row, Fmi::to_string(status.number_of_loaded_files));
        ++column;
      }
      else
      {
        // Latest scan time
        resultTable->set(column, row, "");
        ++column;

        // Next scan time
        resultTable->set(column, row, "");
        ++column;

        // Latest data load time
        resultTable->set(column, row, "");
        ++column;

        // Number of loaded files
        resultTable->set(column, row, "");
        ++column;
      }

      // Configuration
      resultTable->set(column, row, boost::algorithm::join(thisConfig.aliases, ", "));
      ++column;
      resultTable->set(column, row, std::string(thisConfig.directory.c_str()));
      ++column;
      resultTable->set(column, row, thisConfig.pattern_str);
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.isforecast));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.isclimatology));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.isfullgrid));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.isstaticgrid));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.mmap));
      ++column;
      resultTable->set(column, row, thisConfig.type);
      ++column;
      resultTable->set(column, row, thisConfig.leveltype);
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.isrelativeuv));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.refresh_interval_secs));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.number_to_keep));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.update_interval));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.minimum_expires));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.max_age));
      ++column;
      resultTable->set(column, row, Fmi::to_string(thisConfig.maxdistance));

      row++;
    }

    resultTable->setNames(headers);
    return resultTable;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Repository::ContentTable Repository::getParameterInfo(const ProducerList& producerlist) const
{
  try
  {
    std::unique_ptr<Spine::Table> resultTable(new Spine::Table);

    resultTable->setTitle("Querydata parameter information");

    static Spine::TableFormatter::Names headers{"#", "ParamId", "ParamName", "Producers"};

    NFmiEnumConverter converter;
    using ParameterIdProducers = std::map<FmiParameterName, std::vector<std::string>>;

    ParameterIdProducers pip;
    for (const auto& producer : producerlist)
    {
      Fmi::check_cancelled();

      const auto producer_model = itsProducers.find(producer);
      if (producer_model == itsProducers.end() || producer_model->second.empty())
        continue;

      Q q = get(producer);
      q->resetParam();
      while (q->nextParam())
        pip[q->parameterName()].push_back(producer);
    }

    unsigned int row = 0;
    unsigned int parameter_no = 1;
    for (const auto& info : pip)
    {
      FmiParameterName param_id = info.first;

      auto parameter_no_str = Fmi::to_string(parameter_no);
      auto param_id_str = Fmi::to_string(param_id);
      auto param_name_str = converter.ToString(param_id);

      for (const auto& producer : info.second)
      {
        int column = 0;
        resultTable->set(column++, row, parameter_no_str);
        resultTable->set(column++, row, param_id_str);
        resultTable->set(column++, row, param_name_str);
        resultTable->set(column, row, producer);
        row++;
      }
      parameter_no++;
    }

    resultTable->setNames(headers);
    return resultTable;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Repository::ContentTable Repository::getRepoContents(const std::string& timeFormat,
                                                     const std::string& projectionFormat) const
{
  std::string producer;
  return getRepoContents(producer, timeFormat, projectionFormat);
}

Repository::ContentTable Repository::getRepoContents(const std::string& producer,
                                                     const std::string& timeFormat,
                                                     const std::string& projectionFormat) const
{
  try
  {
    static const std::vector<std::string>& ContentTableHeaders =
        *new std::vector<std::string>{"Producer",
                                      "Aliases",
                                      "RI",
                                      "Path",
                                      "Parameters",
                                      "Descriptions",
                                      "Levels",
                                      "Projection",
                                      "OriginTime",
                                      "MinTime",
                                      "MaxTime",
                                      "LoadTime"};

    std::unique_ptr<Fmi::TimeFormatter> timeFormatter(Fmi::TimeFormatter::create(timeFormat));

    std::unique_ptr<Spine::Table> resultTable(new Spine::Table);

    resultTable->setTitle("Available querydata");

    int row = 0;

    for (const auto& prodit : itsProducers)
    {
      // Skip all but the wanted producer
      if (!producer.empty() && producer != prodit.first)
        continue;

      const SharedModels& theseModels = prodit.second;

      const ProducerConfig thisConfig = itsProducerConfigs.find(prodit.first)->second;

      for (const auto& modit : theseModels)
      {
        Fmi::check_cancelled();

        auto model = modit.second;
        auto qi = model->info();

        // Time range
        qi->FirstTime();
        Fmi::DateTime time1 = qi->ValidTime();
        qi->LastTime();
        Fmi::DateTime time2 = qi->ValidTime();
        // File load time
        Fmi::DateTime time3 = model->loadTime();

        // Get the parameter list from querydatainfo
        std::list<std::string> params;
        std::list<std::string> descriptions;
        get_parameter_names(*qi, params, descriptions);

        // Get the available levelvalues
        std::list<std::string> levels = get_level_names(*qi);

        // Get projection string
        std::string projectionText = get_projection_text(*qi, projectionFormat);

        // For nicer output in browsers we replace for example ",PROJCS" with ", PROJCS"
        boost::regex rex(",([A-Z])");
        projectionText = boost::regex_replace(projectionText, rex, ", $1");

        // Create the table

        int column = 0;

        // insert producer name
        resultTable->set(column, row, prodit.first);
        ++column;

        // Insert aliases
        std::string aliases = boost::algorithm::join(thisConfig.aliases, ", ");
        resultTable->set(column, row, aliases);
        ++column;

        // Insert refresh interval
        resultTable->set(column, row, Fmi::to_string(thisConfig.refresh_interval_secs));
        ++column;

        // insert model file path
        resultTable->set(column, row, modit.second->path().string());
        ++column;

        // Insert parameters
        std::string parameters = boost::algorithm::join(params, ", ");
        resultTable->set(column, row, parameters);
        ++column;

        // Insert parameter descriptions
        std::string descs = boost::algorithm::join(descriptions, ", ");
        resultTable->set(column, row, descs);
        ++column;

        // Insert levels
        std::string levs = boost::algorithm::join(levels, ", ");
        resultTable->set(column, row, levs);
        ++column;

        // Insert projection string
        resultTable->set(column, row, projectionText);
        ++column;

        // insert origin time
        resultTable->set(column, row, timeFormatter->format(modit.first));
        ++column;

        // Insert min time
        resultTable->set(column, row, timeFormatter->format(time1));
        ++column;

        // Insert max time
        resultTable->set(column, row, timeFormatter->format(time2));
        ++column;

        // Insert file load time
        resultTable->set(column, row, timeFormatter->format(time3));
        ++column;

        ++row;
      }
    }

    // Insert headers

    Spine::TableFormatter::Names headers;

    for (const auto& p : ContentTableHeaders)
    {
      headers.push_back(p);
    }

    resultTable->setNames(headers);

    return resultTable;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::list<MetaData> Repository::getRepoMetadata(const MetaQueryOptions& theOptions) const
{
  try
  {
    std::list<MetaData> propertyList;

    // Avoid processing all metadata if producer and possibly origintime too are known,
    // collecting all metadata may be quite slow

    if (theOptions.hasProducer())
    {
      if (theOptions.hasOriginTime())
        propertyList = getRepoMetadata(theOptions.getProducer(), theOptions.getOriginTime());
      else
        propertyList = getRepoMetadata(theOptions.getProducer());
    }
    else
      propertyList = getRepoMetadata();

    // Filter according to the given options. Producer and origintime filters
    // might have been used already, but at this point the tests fail quickly,
    // not worth optimizing.

    for (auto iter = propertyList.begin(); iter != propertyList.end();)
    {
      if (!filterProducer(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }
      if (!filterOriginTime(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterFirstTime(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterLastTime(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterParameters(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterLevelTypes(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterLevelValues(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      if (!filterBoundingBox(*iter, theOptions))
      {
        propertyList.erase(iter++);
        continue;
      }

      ++iter;
    }

    return propertyList;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::list<MetaData> Repository::getRepoMetadata(const std::string& producer) const
{
  try
  {
    std::list<MetaData> props;

    const auto producerpos = itsProducers.find(producer);
    if (producerpos == itsProducers.end())
      return props;

    const auto& models = producerpos->second;

    for (const auto& origintime_model : models)
    {
      Fmi::check_cancelled();
      QImpl q(origintime_model.second);
      props.push_back(q.metaData());
    }
    return props;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::list<MetaData> Repository::getRepoMetadata(const std::string& producer,
                                                const Fmi::DateTime& origintime) const
{
  try
  {
    std::list<MetaData> props;

    const auto producerpos = itsProducers.find(producer);
    if (producerpos == itsProducers.end())
      return props;

    const auto& models = producerpos->second;
    const auto modelpos = models.find(origintime);

    if (modelpos == models.end())
      return props;

    QImpl q(modelpos->second);
    props.push_back(q.metaData());

    return props;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::list<MetaData> Repository::getRepoMetadata() const
{
  try
  {
    std::list<MetaData> props;

    for (const auto& producer_models : itsProducers)
    {
      const auto& models = producer_models.second;

      for (const auto& origintime_model : models)
      {
        Fmi::check_cancelled();
        QImpl q(origintime_model.second);
        props.push_back(q.metaData());
      }
    }

    return props;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Repository::MetaObject Repository::getSynchroInfos() const
{
  try
  {
    Repository::MetaObject props;

    for (const auto& prodit : itsProducers)
    {
      const SharedModels& theseModels = prodit.second;

      const ProducerConfig thisConfig = itsProducerConfigs.find(prodit.first)->second;

      std::vector<Fmi::DateTime> origintimes;

      for (const auto& modit : theseModels)
      {
        // Get querydata origintime

        origintimes.push_back(modit.first);
      }

      props.insert(std::make_pair(thisConfig.producer, origintimes));
    }

    return props;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

SharedModel Repository::getModel(const Producer& producer, const std::filesystem::path& path) const
{
  try
  {
    const auto producer_model = itsProducers.find(producer);

    if (producer_model == itsProducers.end())
      return {};

    const auto& models = producer_model->second;

    for (const auto& origintime_model : models)
    {
      const auto& model = origintime_model.second;
      if (model->path() == path)
        return model;
    }

    return {};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Repository::SharedModels Repository::getAllModels(const Producer& producer) const
{
  try
  {
    const auto producer_model = itsProducers.find(producer);

    if (producer_model == itsProducers.end())
      return {};

    return producer_model->second;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void Repository::updateProducerStatus(const std::string& producer,
                                      const Fmi::DateTime& scanTime,
                                      const Fmi::DateTime& nextScanTime)
{
  ProducerStatus& ps = itsProducerStatus[producer];
  ps.latest_scan_time = scanTime;
  ps.next_scan_time = nextScanTime;
}

void Repository::updateProducerStatus(const std::string& producer,
                                      const Fmi::DateTime& dataLoadTime,
                                      unsigned int nFiles)
{
  ProducerStatus& ps = itsProducerStatus[producer];
  ps.latest_data_load_time = dataLoadTime;
  ps.number_of_loaded_files = nFiles;
}

void Repository::verbose(bool flag)
{
  itsVerbose = flag;
}

// ----------------------------------------------------------------------
/*!
 * \brief Utility subroutine
 */
// ----------------------------------------------------------------------

bool Repository::contains(const Repository::SharedModels& models,
                          double lon,
                          double lat,
                          double maxdist,
                          const std::string& levelname)
{
  try
  {
    if (models.empty())
      return false;

    SharedModel smodel = (--models.end())->second;
    const Model& model = *smodel;

    if (!leveltype_ok(model.levelName(), levelname))
      return false;

    auto qinfo = model.info();
    bool result = qinfo->IsInside(NFmiPoint(lon, lat), 1000 * maxdist);
    model.release(qinfo);

    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet

// ======================================================================
