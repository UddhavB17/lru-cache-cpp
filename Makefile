CXX := c++
CXXFLAGS := -std=c++17 -Wall -Wextra -pedantic
TARGET := lru_cache

.PHONY: all clean

all: $(TARGET)

$(TARGET): main.cpp
	$(CXX) $(CXXFLAGS) main.cpp -o $(TARGET)

clean:
	rm -f $(TARGET)
