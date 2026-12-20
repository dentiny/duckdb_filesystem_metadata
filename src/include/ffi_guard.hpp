#pragma once

namespace duckdb {

template <typename T, typename FreeFn>
struct FfiGuard {
	T res;
	FreeFn free_fn;

	FfiGuard(T r, FreeFn f) : res(r), free_fn(f) {
	}
	~FfiGuard() {
		free_fn(&res);
	}
	FfiGuard(const FfiGuard &) = delete;
	FfiGuard &operator=(const FfiGuard &) = delete;
};

} // namespace duckdb
