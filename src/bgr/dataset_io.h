#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace bgr {

// A dense row-major matrix of n rows by dim columns.
template <class T>
struct Matrix {
  uint32_t n = 0;
  uint32_t dim = 0;
  std::vector<T> data;
  const T* row(uint32_t i) const { return data.data() + static_cast<size_t>(i) * dim; }
  T* row(uint32_t i) { return data.data() + static_cast<size_t>(i) * dim; }
};

// Texmex formats: every row is an int32 dimension followed by the values.
// max_rows = 0 reads everything.
Matrix<float> read_fvecs(const std::string& path, uint32_t max_rows = 0);
Matrix<int32_t> read_ivecs(const std::string& path, uint32_t max_rows = 0);
Matrix<float> read_bvecs_as_float(const std::string& path, uint32_t max_rows = 0);
// Big-ANN formats: uint32 n, uint32 dim, then n*dim values.
Matrix<float> read_fbin(const std::string& path, uint32_t max_rows = 0);
Matrix<int32_t> read_ibin(const std::string& path, uint32_t max_rows = 0);

void write_fvecs(const std::string& path, const Matrix<float>& m);
void write_ivecs(const std::string& path, const Matrix<int32_t>& m);
void write_fbin(const std::string& path, const Matrix<float>& m);
void write_ibin(const std::string& path, const Matrix<int32_t>& m);

// Picks the reader from the extension (.fvecs, .bvecs, .fbin, .u8bin).
Matrix<float> read_vectors(const std::string& path, uint32_t max_rows = 0);
// .ivecs or .ibin
Matrix<int32_t> read_int_vectors(const std::string& path, uint32_t max_rows = 0);

}  // namespace bgr
