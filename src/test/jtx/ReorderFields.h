#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Serializer.h>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <vector>

namespace xrpl::test::jtx {

/**
 * Serialize an object with its fields in reverse canonical order.
 *
 * A signature is computed over the canonically sorted fields, so the result of
 * a signed object still carries a valid signature. Only its wire field order
 * differs from the canonical encoding.
 *
 * @param obj The object to serialize. Its signing fields are included.
 * @return The fields of `obj`, serialized in descending field code order.
 */
inline Blob
reverseFieldOrder(STObject const& obj)
{
    std::vector<STBase const*> fields;
    for (std::size_t i = 0; i < obj.getCount(); ++i)
    {
        STBase const& field = obj.peekAtIndex(i);
        if (field.getSType() != STI_NOTPRESENT && field.getFName().shouldInclude(true))
            fields.push_back(&field);
    }
    std::ranges::sort(fields, [](STBase const* a, STBase const* b) {
        return a->getFName().fieldCodeMem < b->getFName().fieldCodeMem;
    });

    Serializer s;
    for (STBase const* field : std::views::reverse(fields))
    {
        field->addFieldID(s);
        field->add(s);
        // STObject::add ends each nested object or array with its end marker.
        SerializedTypeID const sType{field->getSType()};
        if (sType == STI_ARRAY || sType == STI_OBJECT)
            s.addFieldID(sType, 1);
    }
    return s.peekData();
}

}  // namespace xrpl::test::jtx
