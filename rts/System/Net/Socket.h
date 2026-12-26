/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SOCKET_H
#define SOCKET_H

#include <asio/io_service.hpp>
#include <asio/ip/udp.hpp>
#include <asio/ip/tcp.hpp>

#include <cstdint>
#include <vector>


namespace netcode
{

extern asio::io_service netservice;

/**
 * Check if a network error occurred and eventually log it.
 * @returns true if a network error occurred, false otherwise
 */
bool CheckErrorCode(asio::error_code& err);

/// The most a datagram can hold: a buffer of this size never cuts one off.
static constexpr std::size_t MAX_DATAGRAM_SIZE = 65536;

/**
 * Takes the next datagram off a non-blocking socket. An empty datagram and one the network
 * reported undeliverable count too (0 bytes): available() cannot tell an empty one from none
 * and would leave it, and everything behind it, waiting for good.
 * @param buffer grown to MAX_DATAGRAM_SIZE
 * @returns false when none waits or the socket failed (the failure is logged)
 */
bool ReceiveDatagram(asio::ip::udp::socket& socket, std::vector<std::uint8_t>& buffer,
		asio::ip::udp::endpoint& sender, std::size_t& numBytes);

/**
 * Resolves a host name or IP plus port number into a boost UDP end-point,
 * eventually resolving the host, if it is specified as name.
 * @param host name or IP
 */
asio::ip::udp::endpoint ResolveAddr(const std::string& host, int port, asio::error_code* error);

/**
 * Encapsulates the ip::address::from_string(str) function,
 * for sync relevant reasons.
 */
asio::ip::address WrapIP(const std::string& ip,
		asio::error_code* err = NULL);

/**
 * Encapsulates the ip::udp::resolver::resolve(query) function,
 * for sync relevant reasons.
 */
asio::ip::udp::resolver::iterator WrapResolve(
		asio::ip::udp::resolver& resolver,
		asio::ip::udp::resolver::query& query,
		asio::error_code* err = NULL);


asio::ip::address GetAnyAddress(const bool IPv6);

} // namespace netcode

#endif // SOCKET_H
