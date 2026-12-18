#pragma once

#include <cstdint>
#include <ostream>
#include <string>

#include "hand_pointer/dataset_reader.h"

namespace hand_pointer {

class DatasetWriter {
public:
    explicit DatasetWriter(std::ostream& output);

    bool write(const DatasetFrame& frame, std::string* error);

private:
    std::ostream& output_;
    std::int64_t previous_timestamp_ns_ = 0;
    bool have_previous_timestamp_ = false;
};

}  // namespace hand_pointer
