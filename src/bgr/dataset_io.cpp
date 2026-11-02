#include "bgr/dataset_io.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

#include "bgr/common.h"

namespace bgr {

double Rng::normal() {
  double u1 = uniform();
  while (u1 <= 0.0) u1 = uniform();
  const double u2 = uniform();
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * M_PI * u2);
}

namespace {

struct FileCloser {
  void operator()(FILE* f) const {
    if (f) std::fclose(f);
  }
};
using File = std::unique_ptr<FILE, FileCloser>;

File open_or_throw(const std::string& path, const char* mode) {
  File f(std::fopen(path.c_str(), mode));
  if (!f) throw std::runtime_error("cannot open " + path);
  return f;
}

uint64_t file_size(FILE* f) {
  std::fseek(f, 0, SEEK_END);
  const long sz = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  return static_cast<uint64_t>(sz);
}

void read_exact(FILE* f, void* dst, size_t bytes, const std::string& path) {
  if (bytes && std::fread(dst, 1, bytes, f) != bytes) throw std::runtime_error("short read in " + path);
}

void write_exact(FILE* f, const void* src, size_t bytes, const std::string& path) {
  if (bytes && std::fwrite(src, 1, bytes, f) != bytes) throw std::runtime_error("short write in " + path);
}

// Texmex *vecs reader. ElemIn is the on-disk element type, ElemOut the stored one.
template <class ElemIn, class ElemOut>
Matrix<ElemOut> read_xvecs(const std::string& path, uint32_t max_rows) {
  File f = open_or_throw(path, "rb");
  const uint64_t sz = file_size(f.get());
  int32_t dim = 0;
  read_exact(f.get(), &dim, sizeof(dim), path);
  if (dim <= 0) throw std::runtime_error("bad dimension in " + path);
  const uint64_t row_bytes = sizeof(int32_t) + static_cast<uint64_t>(dim) * sizeof(ElemIn);
  if (sz % row_bytes != 0) throw std::runtime_error("size is not a multiple of the row size: " + path);
  uint64_t n = sz / row_bytes;
  if (max_rows && n > max_rows) n = max_rows;
  std::fseek(f.get(), 0, SEEK_SET);

  Matrix<ElemOut> m;
  m.n = static_cast<uint32_t>(n);
  m.dim = static_cast<uint32_t>(dim);
  m.data.resize(n * static_cast<uint64_t>(dim));
  std::vector<ElemIn> buf(static_cast<size_t>(dim));
  for (uint64_t i = 0; i < n; ++i) {
    int32_t d = 0;
    read_exact(f.get(), &d, sizeof(d), path);
    if (d != dim) throw std::runtime_error("inconsistent row dimension in " + path);
    read_exact(f.get(), buf.data(), buf.size() * sizeof(ElemIn), path);
    ElemOut* out = m.row(static_cast<uint32_t>(i));
    for (int32_t j = 0; j < dim; ++j) out[j] = static_cast<ElemOut>(buf[static_cast<size_t>(j)]);
  }
  return m;
}

template <class ElemIn, class ElemOut>
Matrix<ElemOut> read_xbin(const std::string& path, uint32_t max_rows) {
  File f = open_or_throw(path, "rb");
  const uint64_t sz = file_size(f.get());
  uint32_t hdr[2] = {0, 0};
  read_exact(f.get(), hdr, sizeof(hdr), path);
  uint64_t n = hdr[0];
  const uint32_t dim = hdr[1];
  if (dim == 0) throw std::runtime_error("bad dimension in " + path);
  // A partial download of a huge file (e.g. the first 1M rows of Deep1B)
  // keeps the original header; trust the bytes actually present.
  const uint64_t avail = (sz - sizeof(hdr)) / (static_cast<uint64_t>(dim) * sizeof(ElemIn));
  if (avail < n) n = avail;
  if (max_rows && n > max_rows) n = max_rows;
  Matrix<ElemOut> m;
  m.n = static_cast<uint32_t>(n);
  m.dim = dim;
  m.data.resize(n * dim);
  if constexpr (std::is_same_v<ElemIn, ElemOut>) {
    read_exact(f.get(), m.data.data(), m.data.size() * sizeof(ElemIn), path);
  } else {
    std::vector<ElemIn> buf(static_cast<size_t>(dim));
    for (uint64_t i = 0; i < n; ++i) {
      read_exact(f.get(), buf.data(), buf.size() * sizeof(ElemIn), path);
      for (uint32_t j = 0; j < dim; ++j) m.data[i * dim + j] = static_cast<ElemOut>(buf[j]);
    }
  }
  return m;
}

template <class T>
void write_xvecs(const std::string& path, const Matrix<T>& m) {
  File f = open_or_throw(path, "wb");
  const int32_t d = static_cast<int32_t>(m.dim);
  for (uint32_t i = 0; i < m.n; ++i) {
    write_exact(f.get(), &d, sizeof(d), path);
    write_exact(f.get(), m.row(i), sizeof(T) * m.dim, path);
  }
}

template <class T>
void write_xbin(const std::string& path, const Matrix<T>& m) {
  File f = open_or_throw(path, "wb");
  const uint32_t hdr[2] = {m.n, m.dim};
  write_exact(f.get(), hdr, sizeof(hdr), path);
  write_exact(f.get(), m.data.data(), m.data.size() * sizeof(T), path);
}

bool ends_with(const std::string& s, const std::string& suf) {
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

}  // namespace

Matrix<float> read_fvecs(const std::string& p, uint32_t m) {
  return read_xvecs<float, float>(p, m);
}
Matrix<int32_t> read_ivecs(const std::string& p, uint32_t m) {
  return read_xvecs<int32_t, int32_t>(p, m);
}
Matrix<float> read_bvecs_as_float(const std::string& p, uint32_t m) {
  return read_xvecs<uint8_t, float>(p, m);
}
Matrix<float> read_fbin(const std::string& p, uint32_t m) {
  return read_xbin<float, float>(p, m);
}
Matrix<int32_t> read_ibin(const std::string& p, uint32_t m) {
  return read_xbin<int32_t, int32_t>(p, m);
}

void write_fvecs(const std::string& p, const Matrix<float>& m) {
  write_xvecs(p, m);
}
void write_ivecs(const std::string& p, const Matrix<int32_t>& m) {
  write_xvecs(p, m);
}
void write_fbin(const std::string& p, const Matrix<float>& m) {
  write_xbin(p, m);
}
void write_ibin(const std::string& p, const Matrix<int32_t>& m) {
  write_xbin(p, m);
}

Matrix<float> read_vectors(const std::string& path, uint32_t max_rows) {
  if (ends_with(path, ".fvecs")) return read_fvecs(path, max_rows);
  if (ends_with(path, ".bvecs")) return read_bvecs_as_float(path, max_rows);
  if (ends_with(path, ".fbin")) return read_fbin(path, max_rows);
  if (ends_with(path, ".u8bin")) return read_xbin<uint8_t, float>(path, max_rows);
  throw std::runtime_error("unknown vector file extension: " + path);
}

Matrix<int32_t> read_int_vectors(const std::string& path, uint32_t max_rows) {
  if (ends_with(path, ".ivecs")) return read_ivecs(path, max_rows);
  if (ends_with(path, ".ibin")) return read_ibin(path, max_rows);
  throw std::runtime_error("unknown id file extension: " + path);
}

}  // namespace bgr
