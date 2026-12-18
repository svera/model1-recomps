#pragma once

#include <cstdint>

namespace replay_stage_io {

enum class operation : uint32_t {
	create, read, write, output_create, output_write, output_finish, output_publish, output_discard
};

struct request {
	operation op;
	uint32_t size;
	uint64_t offset;
};

struct response {
	int32_t error;
	uint32_t size;
};

constexpr uint32_t max_payload = 256 * 1024;
constexpr int child_socket = 198;
constexpr int reader_socket = 199;

}
