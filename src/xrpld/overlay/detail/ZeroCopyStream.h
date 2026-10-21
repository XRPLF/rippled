#pragma once

#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <boost/asio/buffer.hpp>

#include <google/protobuf/io/zero_copy_stream.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace xrpl {

/**
 * Implements ZeroCopyInputStream around a buffer sequence.
 * @tparam Buffers A type meeting the requirements of ConstBufferSequence.
 * @see
 * https://developers.google.com/protocol-buffers/docs/reference/cpp/google.protobuf.io.zero_copy_stream
 */
template <class Buffers>
class ZeroCopyInputStream : public ::google::protobuf::io::ZeroCopyInputStream
{
private:
    using iterator = Buffers::const_iterator;
    using ConstBuffer = boost::asio::const_buffer;

    // BackUp walks the sequence backwards, which a ConstBufferSequence supports: its iterators are
    // required to be bidirectional.
    static_assert(
        std::bidirectional_iterator<iterator>,
        "xrpl::ZeroCopyInputStream : Buffers must have bidirectional iterators");

    std::size_t count_ = 0;
    iterator first_;  // Where pos_ comes from
    iterator end_;
    ConstBuffer pos_;  // What Next() will return: the unread tail of *first_
    iterator begin_;   // Where the sequence starts; only BackUp reads it

    /**
     * Reads the block the stream is positioned on, so the end of the sequence needs no special case
     * at the call sites. Only first_ and end_ are read, so the constructor can call this in its
     * initializer list.
     *
     * @return The block at the current position, or a null zero-length buffer at the end of the
     *         sequence.
     */
    [[nodiscard]] ConstBuffer
    currentBlock() const
    {
        return (first_ != end_) ? ConstBuffer(*first_) : ConstBuffer(nullptr, 0);
    }

public:
    /**
     * Constructs a stream over @p buffers, which must outlive it.
     *
     * @param buffers Sequence to read from; may be empty.
     */
    explicit ZeroCopyInputStream(Buffers const& buffers);

    /**
     * Deleted so the requirement above is enforced rather than documented: the stream keeps
     * iterators into the sequence, and a temporary is destroyed at the end of the declaration that
     * constructs the stream, leaving every later call reading a dead object.
     *
     * A sequence reached through a reference parameter is an lvalue and still selects the
     * constructor above, so a caller that materializes the sequence in its own full expression is
     * unaffected.
     *
     * The parameter is `const` so that both a const and a non-const temporary select this overload:
     * for an rvalue argument a `Buffers const&&` parameter outranks the `Buffers const&` above,
     * whereas a `Buffers&&` parameter cannot bind a const temporary at all and would let one fall
     * through to the constructor.
     */
    ZeroCopyInputStream(Buffers const&&) = delete;

    /**
     * Hands out the next block of the sequence without copying it.
     *
     * @param data Set to the start of the block.
     * @param size Set to the length of the block, which may be zero.
     * @return `true` if a block was produced, or `false` at the end of the sequence.
     */
    bool
    Next(void const** data, int* size) override;

    /**
     * Returns the last @p rewind bytes handed out, so they are read again.
     *
     * The rewind may span more blocks than the one Next produced last, because protobuf prefetches
     * a block and gives that back along with what it did not read of the current one. It may also
     * end partway into a block that Skip advanced into.
     *
     * @param rewind How many bytes to return; zero returns nothing, and the rewind must not exceed
     *               the bytes read so far.
     */
    void
    BackUp(int rewind) override;

    /**
     * Advances @p advance bytes without reading them, crossing blocks as needed.
     *
     * @param advance How many bytes to skip; zero always succeeds.
     * @return `true` if the whole advance was skipped, or `false` if the sequence ran out or the
     *         advance was negative. A negative advance skips nothing; an advance that runs out
     *         leaves the stream at the end of the sequence.
     */
    bool
    Skip(int advance) override;

    /**
     * Reports how far into the sequence the stream has been read.
     *
     * @return How many bytes have been read, net of any returned by BackUp.
     */
    [[nodiscard]] std::int64_t
    ByteCount() const override
    {
        // A buffer sequence cannot approach the interface's int64_t maximum.
        return unsafeCast<std::int64_t>(count_);
    }
};

//------------------------------------------------------------------------------

template <class Buffers>
ZeroCopyInputStream<Buffers>::ZeroCopyInputStream(Buffers const& buffers)
    : first_(buffers.begin()), end_(buffers.end()), pos_(currentBlock()), begin_(first_)
{
}

template <class Buffers>
bool
ZeroCopyInputStream<Buffers>::Next(void const** data, int* size)
{
    if (first_ == end_)
    {
        *data = nullptr;
        *size = 0;
        return false;
    }

    auto const available = boost::asio::buffer_size(pos_);

    *data = pos_.data();
    // A block comes from a read buffer, so it cannot approach the interface's INT_MAX.
    *size = unsafeCast<int>(available);

    count_ += available;
    ++first_;
    pos_ = currentBlock();
    return true;
}

template <class Buffers>
void
ZeroCopyInputStream<Buffers>::BackUp(int rewind)
{
    XRPL_ASSERT(rewind >= 0, "xrpl::ZeroCopyInputStream::BackUp : non-negative rewind");

    // Nothing to give back, so leave the position alone.
    if (rewind <= 0)
        return;

    auto const requested = static_cast<std::size_t>(rewind);

    XRPL_ASSERT(
        requested <= count_, "xrpl::ZeroCopyInputStream::BackUp : rewind within the bytes read");

    // A rewind past the start is clamped, so the walk below stops at begin_.
    auto remaining = std::min(requested, count_);

    count_ -= remaining;

    // Skip can leave pos_ partway into its block, so give those bytes back before stepping off it.
    if (first_ != end_)
    {
        auto const size = boost::asio::buffer_size(*first_);
        auto const consumed = size - boost::asio::buffer_size(pos_);

        if (remaining <= consumed)
        {
            pos_ = *first_ + (consumed - remaining);
            return;
        }

        remaining -= consumed;
    }

    // The rewind can span earlier blocks, so keep walking back.
    while (first_ != begin_)
    {
        auto const size = boost::asio::buffer_size(*--first_);

        if (remaining <= size)
        {
            pos_ = *first_ + (size - remaining);
            return;
        }

        remaining -= size;
    }

    // The clamped rewind lands in one of the blocks walked over, so the walk always returns.
    // LCOV_EXCL_START
    UNREACHABLE("xrpl::ZeroCopyInputStream::BackUp : rewind past the start of the sequence");
    pos_ = currentBlock();
    // LCOV_EXCL_STOP
}

template <class Buffers>
bool
ZeroCopyInputStream<Buffers>::Skip(int advance)
{
    XRPL_ASSERT(advance >= 0, "xrpl::ZeroCopyInputStream::Skip : non-negative advance");

    // A negative advance skips nothing.
    if (advance < 0)
        return false;  // LCOV_EXCL_LINE

    auto remaining = static_cast<std::size_t>(advance);

    while (remaining > 0)
    {
        if (first_ == end_)
            return false;

        auto const size = boost::asio::buffer_size(pos_);

        if (remaining < size)
        {
            pos_ = pos_ + remaining;
            count_ += remaining;
            return true;
        }

        // The block is consumed whole; loop for whatever remains.
        count_ += size;
        remaining -= size;
        ++first_;
        pos_ = currentBlock();
    }

    return true;
}

}  // namespace xrpl
