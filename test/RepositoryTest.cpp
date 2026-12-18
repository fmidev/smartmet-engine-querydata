#define BOOST_TEST_MODULE RepositoryTest
#include "../querydata/Model.h"
#include "../querydata/Producer.h"
#include "Repository.h"
#include <boost/test/included/unit_test.hpp>
#include <filesystem>
#include <string>

using namespace SmartMet::Engine::Querydata;

namespace
{
const char* const datafile =
    "/usr/share/smartmet/test/data/pal/200808050933_pal_skandinavia_pinta.sqd";
const Producer producer = "pal_skandinavia";

SharedModel load_model()
{
  return Model::create(datafile, producer, "surface", false, true, false, false, 3600, 600, true);
}
}  // namespace

// A producer whose models were all expired by max_age must accept the
// deletion of their files. Throwing here made the directory monitor retry
// the same failing change set forever, so new files were never loaded.

BOOST_AUTO_TEST_CASE(remove_after_expire)
{
  Repository repo;
  repo.add(producer, load_model());
  BOOST_CHECK_EQUAL(repo.originTimes(producer).size(), 1U);

  // The test data file is years old, a one second max_age expires it
  repo.expire(producer, 1);
  BOOST_CHECK(repo.originTimes(producer).empty());

  BOOST_CHECK_NO_THROW(repo.remove(producer, datafile));

  // and new data is accepted afterwards
  repo.add(producer, load_model());
  BOOST_CHECK_EQUAL(repo.originTimes(producer).size(), 1U);
}

BOOST_AUTO_TEST_CASE(remove_unknown)
{
  Repository repo;
  BOOST_CHECK_NO_THROW(repo.remove("no_such_producer", datafile));

  repo.add(producer, load_model());
  BOOST_CHECK_NO_THROW(repo.remove(producer, "/no/such/file.sqd"));
  BOOST_CHECK_EQUAL(repo.originTimes(producer).size(), 1U);

  repo.remove(producer, datafile);
  BOOST_CHECK(repo.originTimes(producer).empty());
}

// The removal functions return the removed models so that data listeners can be told

BOOST_AUTO_TEST_CASE(removed_models_are_returned)
{
  Repository repo;
  auto model = load_model();
  repo.add(producer, model);

  BOOST_CHECK(repo.resize(producer, 1).empty());
  auto removed = repo.resize(producer, 0);
  BOOST_REQUIRE_EQUAL(removed.size(), 1U);
  BOOST_CHECK(removed[0] == model);

  repo.add(producer, model);
  BOOST_CHECK(repo.remove(producer, "/no/such/file.sqd").empty());
  removed = repo.remove(producer, datafile);
  BOOST_REQUIRE_EQUAL(removed.size(), 1U);
  BOOST_CHECK(removed[0] == model);

  repo.add(producer, model);
  BOOST_CHECK(repo.expire(producer, 0).empty());  // zero disables expiration
  removed = repo.expire(producer, 1);
  BOOST_REQUIRE_EQUAL(removed.size(), 1U);
  BOOST_CHECK(removed[0] == model);
}
