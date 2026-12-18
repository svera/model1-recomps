#include "replay_stage_protocol.h"
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace replay_stage_io;

#ifdef REPLAY_STAGE_IO_TESTING
static void block_test(operation op, const char *phase = nullptr)
{
	const char *selected = getenv("M1_STAGE_TEST_OP");
	const char *path = getenv("M1_STAGE_TEST_FIFO");
	const char *notify = getenv("M1_STAGE_TEST_NOTIFY_FD");
	const char *notify_path = getenv("M1_STAGE_TEST_NOTIFY_PATH");
	const char *name = op == operation::create ? "create" :
		op == operation::read ? "read" : op == operation::write ? "write" :
		op == operation::output_create ? "output-create" :
		op == operation::output_write ? "output-write" :
		op == operation::output_finish ? "output-finish" :
		op == operation::output_publish ? "output-publish" : "output-discard";
	if (!selected || !path || (!notify && !notify_path) || std::string(selected) != (phase ? phase : name)) return;
	const bool read_operation = op == operation::read;
	const bool open_operation = op == operation::create || op == operation::output_create;
	const int fd = open(path, open_operation ? O_RDONLY | O_NONBLOCK : O_RDWR);
	if (fd < 0) _exit(3);
	if (notify) {
		const int output = atoi(notify);
		if (write(output, "x", 1) != 1) _exit(4);
	} else {
		const int output = open(notify_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (output < 0) _exit(4);
		const auto pid = std::to_string(getpid());
		if (write(output, pid.data(), pid.size()) != ssize_t(pid.size())) _exit(4);
		close(output);
	}
	char buffer[65536]{};
	if (open_operation) {
		close(fd);
		open(path, O_RDONLY);
	} else if (read_operation) read(fd, buffer, sizeof(buffer));
	else for (;;) if (write(fd, buffer, sizeof(buffer)) <= 0) break;
	close(fd);
}
#endif

static bool transfer(int fd, void *data, size_t size, bool sending)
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

static void serve(int socket, std::atomic<int> &file, bool writer)
{
#ifdef SO_NOSIGPIPE
	int one = 1;
	if (setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) != 0) return;
#endif
	request command{};
	int output = -1;
	std::string output_temp;
	std::filesystem::path output_dir;
	bool output_ready = false;
	while (transfer(socket, &command, sizeof(command), false)) {
		if (command.size > max_payload) return;
		std::vector<char> data(command.size);
		if (command.op != operation::read && !transfer(socket, data.data(), data.size(), false)) return;
#ifdef REPLAY_STAGE_IO_TESTING
		block_test(command.op);
#endif
		response result{};
		std::string reply;
		const int stage = file.load();
		if (writer && command.op == operation::create && stage == -1) {
			const std::filesystem::path directory(std::string(data.begin(), data.end()));
			std::error_code ec;
			std::filesystem::create_directories(directory, ec);
			if (ec) result.error = ec.value();
			else {
				auto name = (directory / "stage-XXXXXX").string();
				const int created = mkstemp(name.data());
				if (created < 0) result.error = errno;
				else if (unlink(name.c_str()) != 0) {
					result.error = errno;
					close(created);
				} else file.store(created);
			}
		} else if (command.op == operation::read && stage >= 0) {
			ssize_t count;
			do count = pread(stage, data.data(), data.size(), off_t(command.offset));
			while (count < 0 && errno == EINTR);
			if (count < 0) result.error = errno;
			else result.size = uint32_t(count);
		} else if (writer && command.op == operation::write && stage >= 0) {
			ssize_t count;
			do count = pwrite(stage, data.data(), data.size(), off_t(command.offset));
			while (count < 0 && errno == EINTR);
			if (count < 0) result.error = errno;
			else result.size = uint32_t(count);
		} else if (writer && command.op == operation::output_create && output_temp.empty()) {
			output_dir = std::string(data.begin(), data.end());
			std::error_code ec;
			std::filesystem::create_directories(output_dir, ec);
			if (ec) result.error = ec.value();
			else {
				output_temp = (output_dir / "final-XXXXXX").string();
				output = mkstemp(output_temp.data());
				if (output < 0) { result.error = errno; output_temp.clear(); }
				else reply = output_temp;
			}
		} else if (writer && command.op == operation::output_write && output >= 0) {
			ssize_t count;
#ifdef REPLAY_STAGE_IO_TESTING
			if (getenv("M1_STAGE_TEST_WRITE_ERROR")) { result.error = EIO; count = -1; }
			else
#endif
			do count = write(output, data.data(), data.size());
			while (count < 0 && errno == EINTR);
			if (count < 0) { if (!result.error) result.error = errno; }
			else result.size = uint32_t(count);
		} else if (writer && command.op == operation::output_finish && output >= 0) {
			if (fsync(output) != 0) result.error = errno;
			if (close(output) != 0 && !result.error) result.error = errno;
			output = -1;
			output_ready = !result.error;
		} else if (writer && command.op == operation::output_publish &&
			output_ready && command.offset > 0) {
			for (uint32_t suffix = 1; suffix != UINT32_MAX; ++suffix) {
				const auto target = output_dir / ("replay-" + std::to_string(command.offset) +
					"-" + std::to_string(suffix) + ".m1r");
				if (link(output_temp.c_str(), target.c_str()) == 0) {
#ifdef REPLAY_STAGE_IO_TESTING
					block_test(command.op, "output-publish-after-link");
#endif
					reply = target.string();
					if (unlink(output_temp.c_str()) != 0) result.error = errno;
					else {
						output_temp.clear();
						output_ready = false;
						const int fd = open(output_dir.c_str(), O_RDONLY);
						if (fd < 0) result.error = errno;
						else {
							if (fsync(fd) != 0) result.error = errno;
							if (close(fd) != 0 && !result.error) result.error = errno;
#ifdef REPLAY_STAGE_IO_TESTING
							if (getenv("M1_STAGE_TEST_PUBLISH_ERROR")) result.error = EIO;
#endif
						}
					}
					break;
				}
				if (errno != EEXIST) { result.error = errno; break; }
				if (suffix == UINT32_MAX - 1) result.error = EEXIST;
			}
		} else if (writer && command.op == operation::output_discard) {
			if (output >= 0 && close(output) != 0) result.error = errno;
			output = -1;
			if (!output_temp.empty() && unlink(output_temp.c_str()) != 0 && errno != ENOENT && !result.error)
				result.error = errno;
			if (!result.error) { output_temp.clear(); output_ready = false; }
		} else result.error = EINVAL;
		if (!reply.empty()) result.size = uint32_t(reply.size());
		if (!transfer(socket, &result, sizeof(result), true)) break;
		if (command.op == operation::read && result.size &&
			!transfer(socket, data.data(), result.size, true)) break;
		if (!reply.empty() && !transfer(socket, reply.data(), reply.size(), true)) break;
	}
	if (output >= 0) close(output);
	if (!output_temp.empty()) unlink(output_temp.c_str());
}

int main()
{
	std::atomic<int> file{-1};
	std::thread reader([&] { serve(reader_socket, file, false); });
	serve(child_socket, file, true);
	shutdown(reader_socket, SHUT_RDWR);
	reader.join();
	if (const int stage = file.load(); stage >= 0) close(stage);
	return 0;
}
