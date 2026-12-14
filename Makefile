CC      = gcc
CXX     = g++
CFLAGS  = -Wall -Wextra -O2 -g -I. -pthread
CXXFLAGS= -std=c++14 -Wall -Wextra -O2 -g -I. -pthread
LDLIBS  = -lm -pthread -lopus

SRV_SRCS = app/server_main.c transport/tcp_ctrl.c transport/udp_media.c io/wav_reader.c io/opus_codec.c
CLI_C_SRCS   = transport/tcp_ctrl.c transport/udp_media.c io/alsa_player.c io/opus_codec.c
CLI_CXX_SRCS = buffer/jitter_buffer.cpp buffer/video_assembler.cpp app/client_main.cpp

all: server client

server: $(SRV_SRCS)
	$(CC) $(CFLAGS) -o $@ $(SRV_SRCS) $(LDLIBS)

client: $(CLI_C_SRCS) $(CLI_CXX_SRCS)
	$(CC) $(CFLAGS) -c transport/tcp_ctrl.c -o transport/tcp_ctrl.o
	$(CC) $(CFLAGS) -c transport/udp_media.c -o transport/udp_media.o
	$(CC) $(CFLAGS) -c io/alsa_player.c -o io/alsa_player.o
	$(CC) $(CFLAGS) -c io/opus_codec.c -o io/opus_codec.o
	$(CXX) $(CXXFLAGS) -c buffer/jitter_buffer.cpp -o buffer/jitter_buffer.o
	$(CXX) $(CXXFLAGS) -c buffer/video_assembler.cpp -o buffer/video_assembler.o
	$(CXX) $(CXXFLAGS) -c app/client_main.cpp -o app/client_main.o
	$(CXX) $(CXXFLAGS) -o $@ transport/tcp_ctrl.o transport/udp_media.o io/alsa_player.o io/opus_codec.o buffer/jitter_buffer.o buffer/video_assembler.o app/client_main.o $(LDLIBS) -lasound

clean:
	rm -f server client transport/*.o io/*.o buffer/*.o app/*.o test_audio.wav received_out.wav
