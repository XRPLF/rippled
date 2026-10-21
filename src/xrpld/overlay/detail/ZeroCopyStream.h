#pragma once

#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <boost/asio/buffer.hpp>

#include <google/protobuf/io/zero_copy_stream.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>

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
    iterator begin_;   // Read only by BackUp, so declared behind the hot members

    /**
     * Converts a count from the stream interface, which measures in int, to the unsigned type
     * buffer sizes use. An unseated result marks a negative count, which a bare cast would turn
     * into a huge size, and keeps it distinct from a valid zero. Each caller asserts the result
     * itself, as the assertion message has to be a literal where it is reported.
     *
     * @param count The count to convert.
     * @return The count as an unsigned value, or an unseated optional if it was negative.
     */
    [[nodiscard]] static std::optional<std::size_t>
    toSize(int count)
    {
        if (count < 0)
            return std::nullopt;  // LCOV_EXCL_LINE

        return static_cast<std::size_t>(count);
    }

    /**
     * Reads the block the stream is positioned on, so that the end of the sequence needs no special
     * case at the call sites. Only first_ and end_ are read, which precede pos_ in the member
     * order, so the constructor can use this in its initializer list.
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
     * The rewind may span more blocks than the one Next produced last, and may end partway into a
     * block that Skip advanced into.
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
    auto const requested = toSize(rewind);

    XRPL_ASSERT(requested.has_value(), "xrpl::ZeroCopyInputStream::BackUp : non-negative count");

    // Nothing to give back, so leave the position alone.
    if (!requested || *requested == 0)
        return;

    XRPL_ASSERT(
        *requested <= count_, "xrpl::ZeroCopyInputStream::BackUp : count within the bytes read");

    // A rewind past the start is clamped, so the walk below stops at begin_.
    auto remaining = std::min(*requested, count_);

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

    // Not reached, as the clamped rewind lands in one of the blocks walked over. The walk leaves
    // first_ at begin_, so this restarts the stream from its first block.
    pos_ = currentBlock();  // LCOV_EXCL_LINE
}

template <class Buffers>
bool
ZeroCopyInputStream<Buffers>::Skip(int advance)
{
    auto const requested = toSize(advance);

    XRPL_ASSERT(requested.has_value(), "xrpl::ZeroCopyInputStream::Skip : non-negative count");

    // A negative advance skips nothing, so the caller must not treat those bytes as consumed.
    if (!requested)
        return false;  // LCOV_EXCL_LINE

    auto remaining = *requested;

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
