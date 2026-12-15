/**
 * @file cece_log_level.hpp
 * @brief The run's log level, from the environment and the configuration.
 *
 * A coupled run cannot call CeceLogger::SetLogLevel: the cap is Fortran and
 * the host owns the executable. The level therefore comes from two places a
 * run can reach without a rebuild, highest precedence first:
 *   1. the environment variable CECE_LOG_LEVEL (debug, info, warning, error;
 *      case-insensitive), which a job card can export without touching a
 *      generated configuration file;
 *   2. the configuration key cece_data.debug_level (any value above 0 means
 *      debug).
 * With neither set the logger's threshold is left as it is.
 *
 * cece_run_log_setup applies the level, so the standalone driver and the
 * NUOPC cap behave the same. With debug on, records are written on every
 * rank; non-root ranks, whose C++ standard output is discarded, get a sink on
 * the real stdout.
 */

#ifndef CECE_LOG_LEVEL_HPP
#define CECE_LOG_LEVEL_HPP

#include <optional>
#include <string_view>

#include "cece/cece_logger.hpp"

namespace cece {

/// The environment variable that sets the log level of a run.
inline constexpr const char* kLogLevelEnvVar = "CECE_LOG_LEVEL";

/**
 * @brief Parse a level name (debug, info, warning, error; case-insensitive,
 *        surrounding whitespace ignored).
 * @return The level, or nullopt for any other text.
 */
std::optional<LogLevel> ParseLogLevel(std::string_view name);

/**
 * @brief Decide the level from the two sources.
 * @param env_value          Value of CECE_LOG_LEVEL; nullptr or empty means unset.
 * @param config_debug_level cece_data.debug_level (0 when absent).
 * @return The level to apply, or nullopt when neither source asks for one.
 * @throws std::invalid_argument naming CECE_LOG_LEVEL when env_value is set
 *         to something that is not a level.
 */
std::optional<LogLevel> ResolveLogLevel(const char* env_value, int config_debug_level);

/**
 * @brief ResolveLogLevel() on the process environment, applied to the logger.
 * @return The level applied, or nullopt when the threshold was left alone.
 * @throws std::invalid_argument as ResolveLogLevel(); the threshold is then unchanged.
 */
std::optional<LogLevel> ApplyLogLevel(int config_debug_level);

}  // namespace cece

#endif  // CECE_LOG_LEVEL_HPP
