/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// MergedWorlds research 18 chunk 18.4a: the core create block's reader (MWCreateBlock.h; MWDevNotes research\18-4-PLAN-Rev1.md section A.3)

#include "MWCreateBlock.h"
#include "ByteBuffer.h"
#include "StringFormat.h"
#include <set>

MWCreateIdentity const* MWCreateBlock::GetIdentity(uint8 world) const
{
    for (MWCreateIdentity const& identity : identities)
        if (identity.world == world)
            return &identity;
    return nullptr;
}

MWCreateClass const* MWCreateBlock::GetClass(uint8 world) const
{
    for (MWCreateClass const& cls : classes)
        if (cls.world == world)
            return &cls;
    return nullptr;
}

MWCreateClass const* MWCreateBlock::GetSlotClass(uint8 slot) const
{
    for (MWCreateClass const& cls : classes)
        if (cls.slot == slot)
            return &cls;
    return nullptr;
}

std::vector<uint8> const* MWCreateBlock::GetSection(uint8 id) const
{
    auto itr = sections.find(id);
    return itr != sections.end() ? &itr->second : nullptr;
}

bool MWCreateBlock::Read(ByteBuffer& packet, std::string& error)
{
    size_t const start = packet.rpos();
    size_t const remaining = packet.size() - start;
    if (remaining == 0 || packet.contents()[start] != MW_CREATE_BLOCK_MARKER)
        return true;    // No block: today's creation

    present = true;
    if (remaining < 4)
    {
        error = "the block's header is cut short";
        packet.rfinish();
        return false;
    }
    packet.read_skip<uint8>();                  // The marker
    uint8 const version = packet.read<uint8>();
    uint16 const length = packet.read<uint16>();
    if (version != MW_CREATE_BLOCK_VERSION)
    {
        error = Acore::StringFormat("block version {} (this server reads {})", uint32(version), MW_CREATE_BLOCK_VERSION);
        packet.rfinish();
        return false;
    }
    if (length < 4 || length > MW_CREATE_BLOCK_MAX_LENGTH || length > packet.size() - packet.rpos())
    {
        error = Acore::StringFormat("block length {} (4 to {}, {} bytes left in the packet)", uint32(length), MW_CREATE_BLOCK_MAX_LENGTH, packet.size() - packet.rpos());
        packet.rfinish();
        return false;
    }

    size_t const end = packet.rpos() + length;
    while (packet.rpos() < end)
    {
        if (end - packet.rpos() < 3)
        {
            error = "a section header runs past the block";
            packet.rpos(end);
            return false;
        }
        uint8 const id = packet.read<uint8>();
        uint16 const sectionLength = packet.read<uint16>();
        if (sectionLength > end - packet.rpos())
        {
            error = Acore::StringFormat("section {} (length {}) runs past the block", uint32(id), uint32(sectionLength));
            packet.rpos(end);
            return false;
        }
        if (sections.count(id))
        {
            error = Acore::StringFormat("section {} sent twice", uint32(id));
            packet.rpos(end);
            return false;
        }
        std::vector<uint8>& bytes = sections[id];
        bytes.resize(sectionLength);
        if (sectionLength)
            packet.read(bytes.data(), sectionLength);
    }

    // The core's sections: their fixed parts must be there; a longer one's tail is a later version's and is ignored
    std::vector<uint8> const* matrix = GetSection(MW_CREATE_SECTION_MATRIX);
    if (!matrix || matrix->size() < 4)
    {
        error = matrix ? "section 1 is shorter than 4 bytes" : "section 1 (roles and alignment) is missing";
        return false;
    }
    role = (*matrix)[0];
    secondaryRole = (*matrix)[1];
    alignment = (*matrix)[2];

    if (std::vector<uint8> const* ids = GetSection(MW_CREATE_SECTION_IDENTITIES))
    {
        if (ids->empty() || ids->size() < 1u + 3u * (*ids)[0])
        {
            error = "section 4's count does not fit its length";
            return false;
        }
        for (uint8 i = 0; i < (*ids)[0]; ++i)
            identities.push_back({ (*ids)[1 + 3 * i], (*ids)[2 + 3 * i], (*ids)[3 + 3 * i] });
    }
    if (std::vector<uint8> const* cls = GetSection(MW_CREATE_SECTION_CLASSES))
    {
        if (cls->empty() || cls->size() < 1u + 4u * (*cls)[0])
        {
            error = "section 5's count does not fit its length";
            return false;
        }
        for (uint8 i = 0; i < (*cls)[0]; ++i)
        {
            uint8 const* e = cls->data() + 1 + 4 * i;
            classes.push_back({ e[0], uint16(e[1] | (uint16(e[2]) << 8)), e[3] });
        }
    }
    if (std::vector<uint8> const* coh = GetSection(MW_CREATE_SECTION_CITY_OF_HEROES))
    {
        if (coh->size() < 4 || coh->size() < 4u + uint32((*coh)[2] | (uint16((*coh)[3]) << 8)))
        {
            error = "section 3 is shorter than its costume length";
            return false;
        }
    }
    if (std::vector<uint8> const* ro = GetSection(MW_CREATE_SECTION_RAGNAROK))
    {
        if (ro->size() < 2)
        {
            error = "section 2 is shorter than 2 bytes";
            return false;
        }
    }
    return true;
}

bool MWCreateBlock::CheckShape(std::string& error) const
{
    std::set<uint8> seen;
    for (MWCreateIdentity const& identity : identities)
    {
        if (identity.world >= MW_CREATE_MAX_WORLDS || identity.gender > 1)     // GENDER_MALE 0, GENDER_FEMALE 1
        {
            error = Acore::StringFormat("section 4 entry world {} gender {} is out of range", uint32(identity.world), uint32(identity.gender));
            return false;
        }
        if (!seen.insert(identity.world).second)
        {
            error = Acore::StringFormat("world {} is twice in section 4", uint32(identity.world));
            return false;
        }
    }
    seen.clear();
    uint32 primaries = 0, secondaries = 0;
    for (MWCreateClass const& cls : classes)
    {
        if (!seen.insert(cls.world).second)
        {
            error = Acore::StringFormat("world {} is twice in section 5", uint32(cls.world));
            return false;
        }
        if (!GetIdentity(cls.world))
        {
            error = Acore::StringFormat("section 5 names a class of world {}, which section 4 does not set up", uint32(cls.world));
            return false;
        }
        bool const pairWorld = cls.world == 0 || cls.world == 5;       // Azeroth, Norrath: the character's pair (D600)
        bool const legal = pairWorld ? (cls.slot == MW_CREATE_SLOT_PRIMARY || cls.slot == MW_CREATE_SLOT_SECONDARY) : cls.slot == MW_CREATE_SLOT_HELD;
        if (!legal)
        {
            error = Acore::StringFormat("slot {} for a class of world {} (worlds 0 and 5: 1 or 2; others: 3, D601)", uint32(cls.slot), uint32(cls.world));
            return false;
        }
        primaries += cls.slot == MW_CREATE_SLOT_PRIMARY;
        secondaries += cls.slot == MW_CREATE_SLOT_SECONDARY;
    }
    if (primaries != 1 || secondaries > 1)
    {
        error = Acore::StringFormat("{} Primary and {} Secondary classes (one Primary, at most one Secondary)", primaries, secondaries);
        return false;
    }
    for (MWCreateIdentity const& identity : identities)
    {
        if (!GetClass(identity.world))
        {
            error = Acore::StringFormat("world {} is set up with no class in section 5", uint32(identity.world));
            return false;
        }
    }
    if (GetSection(MW_CREATE_SECTION_RAGNAROK) && !GetIdentity(1))
    {
        error = "section 2 without world 1 set up";
        return false;
    }
    if (GetSection(MW_CREATE_SECTION_CITY_OF_HEROES) && !GetIdentity(2))
    {
        error = "section 3 without world 2 set up";
        return false;
    }
    return true;
}
