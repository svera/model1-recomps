#pragma once

#include "replay_stage_protocol.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <spawn.h>
#include <span>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <signal.h>
#include <vector>
#include <fcntl.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

extern char **environ;

namespace replay_stage_io {

class process_reaper {
	struct slot { pid_t pid = 0; bool retired = false; bool reserved = false; };
public:
	process_reaper() : thread([this] { run(); }) {}
	~process_reaper()
	{
		{
			std::lock_guard lock(mutex);
			closing = true;
			changed.notify_one();
		}
		thread.join();
	}
	std::optional<size_t> reserve()
	{
		std::lock_guard lock(mutex);
		reap_locked();
		for (size_t i = 0; i < slots.size(); ++i)
			if (!slots[i].reserved) {
				slots[i].reserved = true;
				return i;
			}
		return {};
	}
	void started(size_t index, pid_t pid)
	{
		std::lock_guard lock(mutex);
		slots[index].pid = pid;
	}
	void retire(size_t index)
	{
		std::lock_guard lock(mutex);
		auto &item = slots[index];
		if (!item.pid) item = {};
		else item.retired = true;
		changed.notify_one();
	}
private:
	void reap_locked()
	{
		for (auto &item : slots) {
			if (!item.retired) continue;
			int status = 0;
			const pid_t result = waitpid(item.pid, &status, WNOHANG);
			if (result == item.pid || (result < 0 && errno == ECHILD)) item = {};
		}
	}
	void run()
	{
		std::unique_lock lock(mutex);
		while (!closing) {
			reap_locked();
			changed.wait_for(lock, std::chrono::milliseconds(100));
		}
	}
	std::mutex mutex;
	std::condition_variable changed;
	std::array<slot, 4> slots{};
	bool closing = false;
	std::thread thread;
};

inline process_reaper &reaper()
{
	static process_reaper instance;
	return instance;
}

inline std::filesystem::path helper_path()
{
#if defined(__APPLE__)
	uint32_t size = 0;
	_NSGetExecutablePath(nullptr, &size);
	std::vector<char> path(size);
	if (_NSGetExecutablePath(path.data(), &size) != 0)
		throw std::runtime_error("cannot determine replay helper location");
	return std::filesystem::path(path.data()).parent_path() / "replay-stage-helper";
#elif defined(__linux__)
	std::array<char, 4096> path{};
	const auto size = readlink("/proc/self/exe", path.data(), path.size() - 1);
	if (size < 0 || size_t(size) >= path.size() - 1)
		throw std::runtime_error("cannot determine replay helper location");
	return std::filesystem::path(std::string(path.data(), size_t(size))).parent_path() / "replay-stage-helper";
#else
#error "experimental replay staging helper requires POSIX"
#endif
}

class client {
public:
	client() = default;
	client(const client &) = delete;
	client &operator=(const client &) = delete;
	~client()
	{
		cancel();
		if (socket_fd >= 0) close(socket_fd);
		if (read_fd >= 0) close(read_fd);
	}

	std::string start(const std::filesystem::path &directory)
	{
		if (cancelled.load()) return "replay storage was cancelled";
		const auto path = directory.string();
		if (path.empty() || path.size() > max_payload || path.find('\0') != std::string::npos)
			return "invalid replay storage directory";
		const auto executable = helper_path().string();
		auto slot = reaper().reserve();
		if (!slot) return "too many replay storage helpers are still active";
		std::array<int, 4> sockets{-1, -1, -1, -1};
		const auto close_sockets = [&] { for (int fd : sockets) if (fd >= 0) close(fd); };
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets.data()) != 0 ||
			socketpair(AF_UNIX, SOCK_STREAM, 0, sockets.data() + 2) != 0) {
			const int error = errno;
			close_sockets();
			reaper().retire(*slot);
			return std::string("cannot create replay helper channel: ") + strerror(error);
		}
		for (int &fd : sockets) {
			if (fd == child_socket || fd == reader_socket) {
				const int duplicate = fcntl(fd, F_DUPFD_CLOEXEC, reader_socket + 1);
				if (duplicate < 0) {
					const int error = errno;
					close_sockets();
					reaper().retire(*slot);
					return std::string("cannot configure replay helper channel: ") + strerror(error);
				}
				close(fd);
				fd = duplicate;
			}
			if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
				const int error = errno;
				close_sockets();
				reaper().retire(*slot);
				return std::string("cannot configure replay helper channel: ") + strerror(error);
			}
		}
#ifdef SO_NOSIGPIPE
		int one = 1;
		if (setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) != 0 ||
			setsockopt(sockets[2], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) != 0) {
			const int error = errno;
			close_sockets();
			reaper().retire(*slot);
			return std::string("cannot configure replay helper channel: ") + strerror(error);
		}
#endif
		posix_spawn_file_actions_t actions;
		int error = posix_spawn_file_actions_init(&actions);
		const bool actions_initialized = error == 0;
		posix_spawnattr_t attributes;
		bool attributes_initialized = false;
		if (!error) {
			error = posix_spawnattr_init(&attributes);
			attributes_initialized = error == 0;
		}
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT) && !defined(REPLAY_STAGE_IO_TESTING)
		if (!error) error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
		if (!error) error = posix_spawn_file_actions_adddup2(&actions, sockets[1], child_socket);
		if (!error) error = posix_spawn_file_actions_adddup2(&actions, sockets[3], reader_socket);
		for (int fd : sockets)
			if (!error) error = posix_spawn_file_actions_addclose(&actions, fd);
		pid_t child = 0;
		char *args[] = {const_cast<char *>(executable.c_str()), nullptr};
		if (!error) error = posix_spawn(&child, executable.c_str(), &actions, &attributes, args, environ);
		if (actions_initialized) posix_spawn_file_actions_destroy(&actions);
		if (attributes_initialized) posix_spawnattr_destroy(&attributes);
		close(sockets[1]);
		sockets[1] = -1;
		close(sockets[3]);
		sockets[3] = -1;
		if (error) {
			close_sockets();
			reaper().retire(*slot);
			return std::string("cannot start replay storage helper: ") + strerror(error);
		}
		reaper().started(*slot, child);
		{
			std::lock_guard lock(state_mutex);
			if (cancelled.load()) {
				shutdown(sockets[0], SHUT_RDWR);
				shutdown(sockets[2], SHUT_RDWR);
				close_sockets();
				kill(child, SIGKILL);
				reaper().retire(*slot);
				return "replay storage was cancelled";
			}
			socket_fd = sockets[0];
			read_fd = sockets[2];
			pid = child;
			process_slot = *slot;
		}
		return call(operation::create, 0, std::as_bytes(std::span(path)), {}, nullptr, false);
	}

	std::string read(size_t offset, std::span<uint8_t> bytes, size_t &count, bool playback = false)
	{
		return call(operation::read, offset, {}, std::as_writable_bytes(bytes), &count, playback);
	}
	std::string write(size_t offset, std::span<const uint8_t> bytes, size_t &count)
	{
		return call(operation::write, offset, std::as_bytes(bytes), {}, &count, false);
	}
	std::string create_output(const std::filesystem::path &directory, std::string &path)
	{
		const auto name = directory.string();
		if (name.empty() || name.size() > max_payload || name.find('\0') != std::string::npos)
			return "invalid replay output directory";
		std::vector<std::byte> reply(max_payload);
		size_t count = 0;
		auto error = call(operation::output_create, 0, std::as_bytes(std::span(name)), reply, &count, false);
		if (error.empty()) {
			if (!count) return "invalid replay storage helper response";
			path.assign(reinterpret_cast<const char *>(reply.data()), count);
		}
		return error;
	}
	std::string write_output(std::span<const uint8_t> bytes, size_t &count)
	{
		return call(operation::output_write, 0, std::as_bytes(bytes), {}, &count, false);
	}
	std::string finish_output()
	{
		return call(operation::output_finish, 0, {}, {}, nullptr, false);
	}
	std::string publish_output(int64_t started, std::filesystem::path &path)
	{
		if (started <= 0) return "invalid replay publication timestamp";
		std::vector<std::byte> reply(max_payload);
		size_t count = 0;
		auto error = call(operation::output_publish, uint64_t(started), {}, reply, &count, false);
		if (count) path = std::string(reinterpret_cast<const char *>(reply.data()), count);
		return error;
	}
	std::string discard_output()
	{
		return call(operation::output_discard, 0, {}, {}, nullptr, false);
	}
	bool is_cancelled() const { return cancelled.load(); }
	void cancel()
	{
		cancelled.store(true);
		std::lock_guard lock(state_mutex);
		if (socket_fd >= 0) shutdown(socket_fd, SHUT_RDWR);
		if (read_fd >= 0) shutdown(read_fd, SHUT_RDWR);
		if (pid) {
			if (kill(pid, SIGKILL) != 0 && errno != ESRCH)
				fprintf(stderr, "replay storage helper cancellation failed: %s\n", strerror(errno));
			reaper().retire(process_slot);
			pid = 0;
		}
	}

private:
	bool transfer(int fd, void *data, size_t size, bool sending)
	{
		auto *bytes = static_cast<char *>(data);
		while (size) {
#ifdef MSG_NOSIGNAL
			const int flags = sending ? MSG_NOSIGNAL : 0;
#else
			const int flags = 0;
#endif
			const ssize_t count = sending ? send(fd, bytes, size, flags) : recv(fd, bytes, size, 0);
			if (count < 0 && errno == EINTR) continue;
			if (count <= 0) return false;
			bytes += count;
			size -= size_t(count);
		}
		return true;
	}
	std::string call(operation op, size_t offset, std::span<const std::byte> input,
		std::span<std::byte> output, size_t *count, bool playback)
	{
		std::lock_guard lock(playback ? reader_mutex : io_mutex);
		if (cancelled.load()) return "replay storage was cancelled";
		const int fd = playback ? read_fd : socket_fd;
		const size_t length = op == operation::read ? output.size() : input.size();
		if (length > max_payload) return "replay storage request is too large";
		request command{op, uint32_t(length), offset};
		response result{};
		if (!transfer(fd, &command, sizeof(command), true) ||
			(!input.empty() && !transfer(fd, const_cast<std::byte *>(input.data()), input.size(), true)) ||
			!transfer(fd, &result, sizeof(result), false))
			return cancelled.load() ? "replay storage was cancelled" : "replay storage helper disconnected";
		const bool has_reply = op == operation::read || op == operation::output_create ||
			op == operation::output_publish;
		if (result.size > (has_reply ? output.size() : length))
			return "invalid replay storage helper response";
		if (has_reply && result.size && !transfer(fd, output.data(), result.size, false))
			return cancelled.load() ? "replay storage was cancelled" : "replay storage helper disconnected";
		if (count) *count = result.size;
		if (result.error) {
			const std::string published = op == operation::output_publish && result.size ?
				"replay saved at " + std::string(reinterpret_cast<const char *>(output.data()), result.size) +
					", but publication did not finish: " : "replay storage I/O failed: ";
			return published + strerror(result.error);
		}
		return {};
	}
	std::atomic<bool> cancelled{false};
	std::mutex state_mutex, io_mutex, reader_mutex;
	int socket_fd = -1, read_fd = -1;
	pid_t pid = 0;
	size_t process_slot = 0;
};

}
