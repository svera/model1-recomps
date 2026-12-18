#pragma once

#include "../games/game.h"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <type_traits>
#include <utility>

namespace replay_fields {

// Field schema version 1. Multibyte values use little-endian order; floats use
// their IEEE 754 bit patterns. The enclosing replay supplies framing/checksums.
constexpr uint32_t VERSION = 1;
constexpr size_t MAX_BYTES = 64 * 1024 * 1024;
constexpr size_t MAX_ELEMENTS = 4 * 1024 * 1024;

template<typename T> struct is_vector : std::false_type {};
template<typename T, typename A> struct is_vector<std::vector<T, A>> : std::true_type {};
template<typename T> struct is_array : std::false_type {};
template<typename T, size_t N> struct is_array<std::array<T, N>> : std::true_type {};
template<typename T> struct is_optional : std::false_type {};
template<typename T> struct is_optional<std::optional<T>> : std::true_type {};
template<typename T> struct is_map : std::false_type {};
template<typename K, typename V, typename C, typename A>
struct is_map<std::map<K, V, C, A>> : std::true_type {};
template<typename> inline constexpr bool unsupported = false;
template<typename T> inline constexpr bool bulk_scalar =
	(std::is_integral_v<T> && !std::is_same_v<T, bool>) || std::is_floating_point_v<T>;

struct no_custom_fields {
	template<typename Archive, typename T> static void fields(Archive &, T &)
	{
		static_assert(unsupported<T>, "replay field requires an explicit schema");
	}
};

template<bool Reading, typename Custom = no_custom_fields> class archive {
public:
	static constexpr bool reading = Reading;
	bool valid = true;

	explicit archive(std::vector<uint8_t> &output, std::vector<size_t> *sections = nullptr) requires (!Reading)
		: out(&output), offset(output.size()), sections(sections) {
		if (offset > MAX_BYTES) valid = false;
	}
	explicit archive(std::span<const uint8_t> input) requires Reading : in(input) {
		if (input.size() > MAX_BYTES) valid = false;
	}

	size_t position() const { return offset; }
	bool finished() const { return valid && offset == in.size(); }
	void section(const char *) {
		if constexpr (!Reading) if (sections) sections->push_back(offset);
	}

	template<typename... T> void operator()(T &...items) { (value(items), ...); }

	template<typename T> void fixed(std::vector<T> &items)
	{
		if (!valid) return;
		if constexpr (!Reading) value(items);
		else {
			uint32_t n = 0;
			scalar(n);
			if (!valid || n != items.size()) { valid = false; return; }
			if constexpr (std::endian::native == std::endian::little && bulk_scalar<T>)
				bulk(items.data(), items.size());
			else for (auto &item : items) { if (!valid) break; value(item); }
		}
	}

	template<typename T, typename F> void sequence(T &items, F visit)
	{
		if (!valid) return;
		uint32_t n = 0;
		if constexpr (!Reading) {
			if (items.size() > MAX_ELEMENTS) { valid = false; return; }
			n = uint32_t(items.size());
		}
		scalar(n);
		if constexpr (Reading) {
			if (!reserve(n, sizeof(typename T::value_type))) return;
			items.resize(n);
		}
		for (auto &item : items) { if (!valid) break; visit(*this, item); }
	}

	template<typename T> void value(T &item)
	{
		using U = std::remove_cv_t<T>;
		if (!valid) return;
		if constexpr (std::is_same_v<U, bool>) {
			uint8_t v = 0;
			if constexpr (!Reading) v = item ? 1 : 0;
			scalar(v);
			if constexpr (Reading) {
				if (v > 1) valid = false;
				else item = v != 0;
			}
		} else if constexpr (std::is_integral_v<U> && !std::is_same_v<U, bool>) {
			static_assert(sizeof(U) == 1 || sizeof(U) == 2 || sizeof(U) == 4 || sizeof(U) == 8);
			scalar(item);
		} else if constexpr (std::is_floating_point_v<U>) {
			static_assert(std::numeric_limits<U>::is_iec559 && (sizeof(U) == 4 || sizeof(U) == 8));
			using Bits = std::conditional_t<sizeof(U) == 4, uint32_t, uint64_t>;
			Bits bits = 0;
			if constexpr (!Reading) bits = std::bit_cast<Bits>(item);
			scalar(bits);
			if constexpr (Reading) if (valid) item = std::bit_cast<U>(bits);
		} else if constexpr (std::is_array_v<U> || is_array<U>::value) {
			using Element = std::remove_cv_t<std::remove_reference_t<decltype(*std::data(item))>>;
			if constexpr (std::endian::native == std::endian::little && bulk_scalar<Element>)
				bulk(std::data(item), std::size(item));
			else for (auto &element : item) value(element);
		} else if constexpr (is_vector<U>::value) {
			static_assert(!std::is_same_v<typename U::value_type, bool>);
			uint32_t n = 0;
			if constexpr (!Reading) {
				if (item.size() > MAX_ELEMENTS) { valid = false; return; }
				n = uint32_t(item.size());
			}
			scalar(n);
			if constexpr (Reading) {
				if (!reserve(n, sizeof(typename U::value_type))) return;
				item.resize(n);
			}
			using Element = typename U::value_type;
			if constexpr (std::endian::native == std::endian::little && bulk_scalar<Element>)
				bulk(item.data(), item.size());
			else for (auto &element : item) { if (!valid) break; value(element); }
		} else if constexpr (is_optional<U>::value) {
			bool present = item.has_value();
			value(present);
			if constexpr (Reading) {
				if (!valid) return;
				if (present) item.emplace();
				else item.reset();
			}
			if (present) value(*item);
		} else if constexpr (is_map<U>::value) {
			uint32_t n = 0;
			if constexpr (!Reading) {
				if (item.size() > MAX_ELEMENTS) { valid = false; return; }
				n = uint32_t(item.size());
			}
			scalar(n);
			if constexpr (Reading) {
				if (!reserve(n, sizeof(typename U::value_type) + 3 * sizeof(void *))) return;
				item.clear();
				for (uint32_t i = 0; i < n && valid; ++i) {
					typename U::key_type key{};
					typename U::mapped_type mapped{};
					value(key);
					value(mapped);
					if (valid && !item.emplace(std::move(key), std::move(mapped)).second) valid = false;
				}
			} else {
				for (auto &[key, mapped] : item) { value(key); value(mapped); }
			}
		} else if constexpr (std::is_same_v<U, game::model_bounds>) {
			(*this)(item.center, item.extent, item.radius);
		} else if constexpr (std::is_same_v<U, game::render_object>) {
			(*this)(item.texture, item.polygon, item.size, item.owner, item.transform,
				item.fade, item.bounds, item.key, item.light);
		} else if constexpr (std::is_same_v<U, game::record_visibility>) {
			(*this)(item.owner, item.position, item.culled);
		} else if constexpr (std::is_same_v<U, game::replay_camera_rig>) {
			(*this)(item.owner, item.views, item.eye_turns, item.sky_scroll, item.zoom,
				item.cut, item.anchor, item.texture, item.polygon);
		} else {
			Custom::fields(*this, item);
		}
	}

private:
	template<typename T> void bulk(T *data, size_t count)
	{
		using U = std::remove_cv_t<T>;
		static_assert(sizeof(U) == 1 || sizeof(U) == 2 || sizeof(U) == 4 || sizeof(U) == 8);
		static_assert(!std::is_floating_point_v<U> || std::numeric_limits<U>::is_iec559);
		static_assert(!std::is_floating_point_v<U> || sizeof(U) == 4 || sizeof(U) == 8);
		if (!valid) return;
		const size_t remaining = Reading ? in.size() - offset : MAX_BYTES - offset;
		if (count > remaining / sizeof(U)) { valid = false; return; }
		const size_t bytes = count * sizeof(U);
		if constexpr (Reading) {
			if (bytes) std::memcpy(data, in.data() + offset, bytes);
		} else if (bytes) {
			const auto *first = reinterpret_cast<const uint8_t *>(data);
			out->insert(out->end(), first, first + bytes);
		}
		offset += bytes;
	}

	template<typename T> void scalar(T &item)
	{
		if (!valid) return;
		using U = std::make_unsigned_t<std::remove_cv_t<T>>;
		if constexpr (Reading) {
			if (sizeof(T) > in.size() - offset) { valid = false; return; }
			U bits = 0;
			for (size_t i = 0; i < sizeof(T); ++i) bits |= U(in[offset++]) << (8 * i);
			item = std::bit_cast<std::remove_cv_t<T>>(bits);
		} else {
			if (sizeof(T) > MAX_BYTES - offset) { valid = false; return; }
			const U bits = std::bit_cast<U>(item);
			for (size_t i = 0; i < sizeof(T); ++i) out->push_back(uint8_t(bits >> (8 * i)));
			offset += sizeof(T);
		}
	}

	bool reserve(uint32_t count, size_t element_size)
	{
		if (!valid || count > MAX_ELEMENTS || count > in.size() - offset ||
			(count && element_size > (MAX_BYTES - allocated) / count)) {
			valid = false;
			return false;
		}
		allocated += size_t(count) * element_size;
		return true;
	}

	std::vector<uint8_t> *out = nullptr;
	std::span<const uint8_t> in;
	size_t offset = 0, allocated = 0;
	std::vector<size_t> *sections = nullptr;
};

using writer = archive<false>;
using reader = archive<true>;

}
