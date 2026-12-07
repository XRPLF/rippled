# AGENTS.md — overlay

See [README.md](./README.md) for the peer-protocol handshake, clustering, gossip, and monitoring design.

Gate a change in peer-protocol behaviour on a new `ProtocolVersion`, and keep the old behaviour for peers on older versions. This includes relaying: convert a message received from a peer on one version before forwarding it to a peer on another.
