#pragma once

#include "replay_block_codec.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace replay_file_store {

namespace detail {

inline std::atomic<uint64_t> temporary_sequence{0};

inline std::string system_error(const std::string &operation, const std::filesystem::path &path)
{
#if defined(_WIN32)
	return operation + " " + path.string() + ": " + std::error_code(errno, std::generic_category()).message();
#else
	return operation + " " + path.string() + ": " +
		std::error_code(errno, std::generic_category()).message();
#endif
}

inline int create_exclusive(const std::filesystem::path &path)
{
#if defined(_WIN32)
	return _open(path.string().c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
	return open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
#endif
}

inline bool write_all(int fd, std::span<const uint8_t> bytes)
{
	size_t offset = 0;
	while (offset < bytes.size()) {
#if defined(_WIN32)
		const unsigned int count = unsigned(std::min<size_t>(bytes.size() - offset, INT_MAX));
		const int written = _write(fd, bytes.data() + offset, count);
#else
		const ssize_t written = write(fd, bytes.data() + offset, bytes.size() - offset);
#endif
		if (written < 0) {
#if !defined(_WIN32)
			if (errno == EINTR) continue;
#endif
			return false;
		}
		if (!written) { errno = EIO; return false; }
		offset += size_t(written);
	}
	return true;
}

inline bool flush_file(int fd)
{
#if defined(_WIN32)
	return _commit(fd) == 0;
#else
	return fsync(fd) == 0;
#endif
}

inline int close_file(int fd)
{
#if defined(_WIN32)
	return _close(fd);
#else
	return close(fd);
#endif
}

inline bool flush_directory(const std::filesystem::path &directory)
{
#if defined(_WIN32)
	(void)directory;
	return true;
#else
	const int fd = open(directory.c_str(), O_RDONLY);
	if (fd < 0) return false;
	const bool ok = fsync(fd) == 0;
	const int saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return ok;
#endif
}

inline std::string temporary_name(const std::filesystem::path &destination)
{
	const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
	return destination.string() + ".tmp-" + std::to_string(ticks) + "-" +
		std::to_string(temporary_sequence.fetch_add(1, std::memory_order_relaxed));
}

}

inline std::string save(const std::filesystem::path &directory, int64_t started_unix_seconds,
	std::span<const uint8_t> bytes, std::filesystem::path &saved_path)
{
	if (started_unix_seconds <= 0 || bytes.empty() || bytes.size() > replay_blocks::MAX_FILE_BYTES)
		return "invalid replay file data";
	std::error_code ec;
	std::filesystem::create_directories(directory, ec);
	if (ec) return "could not create replay directory " + directory.string() + ": " + ec.message();
	if (!std::filesystem::is_directory(directory, ec) || ec)
		return "replay path is not a directory: " + directory.string();

	const auto stem = directory / ("replay-" + std::to_string(started_unix_seconds));
	for (uint32_t suffix = 1; suffix != UINT32_MAX; ++suffix) {
		const std::filesystem::path destination = stem.string() + "-" + std::to_string(suffix) + ".m1r";
		const auto temporary = detail::temporary_name(destination);
		const int fd = detail::create_exclusive(temporary);
		if (fd < 0) {
			if (errno == EEXIST) continue;
			return detail::system_error("could not create temporary replay", temporary);
		}
		bool ok = detail::write_all(fd, bytes);
		if (ok) ok = detail::flush_file(fd);
		const int write_errno = errno;
		const int close_result = detail::close_file(fd);
		if (!ok || close_result != 0) {
			if (ok) errno = errno ? errno : EIO;
			else errno = write_errno;
			const std::string error = detail::system_error("could not finish temporary replay", temporary);
			std::filesystem::remove(temporary, ec);
			return error;
		}

		std::filesystem::create_hard_link(temporary, destination, ec);
		if (ec) {
			const bool collision = ec == std::errc::file_exists;
			const std::string error = "could not publish replay " + destination.string() + ": " + ec.message();
			std::error_code cleanup;
			std::filesystem::remove(temporary, cleanup);
			if (cleanup) return error + "; temporary replay cleanup failed: " + cleanup.message();
			if (collision) continue;
			return error;
		}
		saved_path = destination;
		std::filesystem::remove(temporary, ec);
		if (ec) return "replay saved at " + destination.string() +
			" but temporary link could not be removed: " + ec.message();
		if (!detail::flush_directory(directory))
			return detail::system_error("replay saved but directory sync failed", directory);
		return {};
	}
	return "replay filename limit reached";
}

inline std::string load(const std::filesystem::path &path, std::vector<uint8_t> &bytes)
{
	std::error_code ec;
	if (!std::filesystem::is_regular_file(path, ec) || ec)
		return "replay file is unavailable: " + path.string() + (ec ? ": " + ec.message() : "");
	const uintmax_t size = std::filesystem::file_size(path, ec);
	if (ec) return "could not inspect replay file " + path.string() + ": " + ec.message();
	if (size < 24 || size > replay_blocks::MAX_FILE_BYTES) return "invalid replay file size";
	try {
		std::vector<uint8_t> result;
		result.resize(static_cast<size_t>(size));
		std::ifstream input(path, std::ios::binary);
		if (!input) return "could not open replay file: " + path.string();
		input.read(reinterpret_cast<char *>(result.data()), std::streamsize(result.size()));
		if (!input || input.gcount() != std::streamsize(result.size()))
			return "could not read complete replay file: " + path.string();
		if (input.peek() != std::char_traits<char>::eof()) return "replay file changed while being read";
		if (input.bad()) return "could not finish reading replay file: " + path.string();
		bytes = std::move(result);
		return {};
	} catch (const std::bad_alloc &) {
		return "could not allocate replay file";
	}
}

inline std::string remove(const std::filesystem::path &path)
{
	std::error_code ec;
	if (!std::filesystem::is_regular_file(path, ec) || ec)
		return "replay file is unavailable: " + path.string() + (ec ? ": " + ec.message() : "");
	if (!std::filesystem::remove(path, ec))
		return "could not delete replay file " + path.string() +
			(ec ? ": " + ec.message() : ": file was not removed");
	return {};
}

}
