CXX = g++
CXXFLAGS = -std=c++17 -Wall -Wextra

ALL_TARGETS = twmailer-server twmailer-client

all: $(ALL_TARGETS)

twmailer-server: twmailer-server.cpp
	$(CXX) $(CXXFLAGS) twmailer-server.cpp -o twmailer-server

twmailer-client: twmailer-client.cpp
	$(CXX) $(CXXFLAGS) twmailer-client.cpp -o twmailer-client

clean:
	rm -f $(ALL_TARGETS) *.o
	