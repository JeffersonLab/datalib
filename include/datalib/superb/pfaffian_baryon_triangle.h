#pragma once

#ifdef SUPERBBLAS_USE_CBLAS
#  ifdef SUPERBBLAS_USE_MKL
#    include <mkl.h>
#  else
#    include <superbblas/cblas.h>
#  endif
#endif
#include <algorithm>
#include <array>
#include <complex>
#include <cstddef>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace Hadron::pfaffian_detail
{
  namespace baryon_triangle
  {
    using Complex = std::complex<double>;
    using Tensors = std::array<const Complex*,3>;

    // Only the left input may be a column slice of a wider row-major matrix.
    inline void multiply(int rows, int cols, int inner, const Complex* left, int stride,
                         const Complex* right, Complex* output)
    {
#ifdef SUPERBBLAS_USE_CBLAS
      const Complex one{1.}, zero{};
      cblas_zgemm(CblasRowMajor,CblasNoTrans,CblasNoTrans,rows,cols,inner,
                  &one,left,stride,right,cols,&zero,output,cols);
#else
      for (int i = 0; i < rows; ++i)
      {
        const auto* row = left + std::size_t(i)*stride;
        std::fill_n(output,cols,Complex{});
        for (int k = 0; k < inner; ++k)
          for (int j = 0; j < cols; ++j)
            output[j] += row[k] * right[std::size_t(k)*cols+j];
        output += cols;
      }
#endif
    }

    // Name the nine links by their position in the sink-by-source table
    //
    //      u a b
    //      c v d
    //      e f w
    //
    // Match the diagonal and group the remaining opposite links in pairs.
    // With S = sink and R = source the three matrices are
    //
    // A[be,ca] = sum_u R0[u,c,e] S0[u,a,b]
    // B[ca,fd] = sum_v R1[a,v,f] S1[c,v,d]
    // C[fd,be] = sum_w S2[e,f,w] R2[b,d,w].
    //
    // Produce C transposed so the final trace is a contiguous bilinear dot.
    inline Complex contract(int m, const Tensors& sink, const Tensors& source,
                            std::size_t matrixElements, std::size_t panelElements)
    {
      if (m <= 0 || m > std::numeric_limits<int>::max()/m/m)
        throw std::invalid_argument("Invalid baryon triangle mode count");
      for (int i = 0; i < 3; ++i)
        if (!sink[i] || !source[i]) throw std::invalid_argument("Missing baryon triangle tensor");
      const int width = m*m;
      const auto rowsFor = [&](std::size_t elements) {
        return int(std::min<std::size_t>(width,elements/width));
      };
      const int middleRows = rowsFor(matrixElements), panelRows = rowsFor(panelElements);
      if (!middleRows || !panelRows)
        throw std::length_error("Insufficient space for a baryon triangle row");
      const int packRows = std::min(m,panelRows);
      std::vector<Complex> middle(std::size_t(middleRows)*width);
      std::vector<Complex> panel(std::size_t(panelRows)*width), product(panel.size());
      std::vector<Complex> packed(std::size_t(packRows)*width), right(width);

      // For fixed first index, a run of r matrix rows is one (r*m) x m
      // GEMM. Pack the left rank-three factor once when it fits. At larger
      // dimensions pack only the slices needed for the current run.
      enum class Matrix { first, middle, last };
      Matrix cached = Matrix::last;
      const auto formRows = [&](Matrix which, int begin, int count, Complex* output) {
        for (int row = begin; row < begin+count; )
        {
          const int x = row/m, y = row%m;
          const int run = std::min({m-y,begin+count-row,packRows});
          const Complex* lhs;
          const Complex* rhs;
          if (which == Matrix::last)
          {
            lhs = sink[2] + y*width;
            for (int w = 0; w < m; ++w)
              for (int d = 0; d < m; ++d)
                right[w*m+d] = source[2][x*width+d*m+w];
            rhs = right.data();
          }
          else
          {
            const int start = packRows == m ? 0 : y;
            if (cached != which || packRows < m)
            {
              const int slices = packRows == m ? m : run;
              for (int i = 0; i < slices; ++i)
                for (int j = 0; j < m; ++j)
                  for (int k = 0; k < m; ++k)
                    packed[i*width+j*m+k] = which == Matrix::first
                        ? source[0][k*width+j*m+start+i]    // e,c,u
                        : source[1][(start+i)*width+k*m+j]; // a,f,v
              cached = which;
            }
            lhs = packed.data() + (y-start)*width;
            if (which == Matrix::first)
            {
              for (int u = 0; u < m; ++u)
                for (int a = 0; a < m; ++a)
                  right[u*m+a] = sink[0][u*width+a*m+x];
              rhs = right.data();
            }
            else rhs = sink[1] + x*width;
          }
          multiply(run*m,m,m,lhs,m,rhs,output);
          row += run;
          output += run*width;
        }
      };

      // tr(ABC) = sum_{I,J,K} A[I,J] B[J,K] C[K,I]. Keep B across
      // all panels of I. If B is too large, sum disjoint strips of J.
      Complex sum{};
      for (int j = 0; j < width; j += middleRows)
      {
        const int inner = std::min(middleRows,width-j);
        formRows(Matrix::middle,j,inner,middle.data());
        for (int i = 0; i < width; i += panelRows)
        {
          const int rows = std::min(panelRows,width-i);
          formRows(Matrix::first,i,rows,panel.data());
          multiply(rows,width,inner,panel.data()+j,width,middle.data(),product.data());
          formRows(Matrix::last,i,rows,panel.data());
          for (int r = 0; r < rows; ++r)
          {
            const auto offset = std::size_t(r)*width;
            const auto* row = panel.data() + offset;
            sum += std::inner_product(row,row+width,product.data()+offset,Complex{});
          }
        }
      }
      return sum;
    }
  }

  // All nine propagators have already been absorbed. Each input is a
  // row-major m^3 mode tensor, with axes ordered by the opposite endpoint.
  // At m=128 store B (4 GiB), two 512 MiB panels and a 32 MiB packing
  // buffer. One m^6 multiply and three m^5 contractions suffice.
  inline std::complex<double> baryonTriangle(int m,
      const std::array<const std::complex<double>*,3>& sink,
      const std::array<const std::complex<double>*,3>& source)
  {
    return baryon_triangle::contract(m,sink,source,std::size_t{1} << 28,std::size_t{1} << 25);
  }
}
