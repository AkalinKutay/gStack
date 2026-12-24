#pragma once

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// The lines of vectors.txt, which gen_vectors.py describes, by their first field.
namespace gstack::ran {

inline std::vector<std::vector<std::string>> reference_lines(const std::string& kind) {
  std::ifstream file(GSTACK_VECTORS_DIR "/../ran/mac_tables/vectors.txt");
  std::vector<std::vector<std::string>> found;
  for (std::string line; std::getline(file, line);) {
    std::vector<std::string> fields;
    std::istringstream in(line);
    for (std::string field; std::getline(in, field, '|');) {
      fields.push_back(field);
    }
    if (!fields.empty() && fields[0] == kind) {
      found.push_back(fields);
    }
  }
  EXPECT_FALSE(found.empty()) << kind;
  return found;
}

}  // namespace gstack::ran
