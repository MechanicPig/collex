from random import Random

import pytest

from collex import IdentityDict, IdentitySet, OrderedDict


@pytest.mark.parametrize('seed', [0, 1, 2])
def test_ordered_dict_matches_list_model(seed: int) -> None:
    rng = Random(seed)
    mapping: OrderedDict[int, int] = OrderedDict()
    values: dict[int, int] = {}
    order: list[int] = []

    for value in range(500):
        key = rng.randrange(32)
        action = rng.randrange(5)
        if action == 0 or not order:
            if key not in values:
                order.append(key)
            mapping[key] = values[key] = value
        elif action == 1 and key in values:
            del mapping[key]
            del values[key]
            order.remove(key)
        elif action == 2:
            first, second = rng.choices(order, k=2)
            mapping.swap(first, second)
            i, j = order.index(first), order.index(second)
            order[i], order[j] = order[j], order[i]
        elif action == 3:
            anchor = rng.choice(order)
            if key not in values:
                mapping.insert_before(anchor, key, value)
                values[key] = value
                order.insert(order.index(anchor), key)
            elif key != anchor:
                mapping.move_before(key, anchor)
                order.remove(key)
                order.insert(order.index(anchor), key)
        else:
            assert mapping.popitem(last=False) == (order[0], values.pop(order[0]))
            order.pop(0)

        assert list(mapping.items()) == [(key, values[key]) for key in order]
        assert list(reversed(mapping)) == order[::-1]


@pytest.mark.parametrize('seed', [0, 1, 2])
def test_identity_containers_match_id_model(seed: int) -> None:
    rng = Random(seed)
    keys = [[i % 3] for i in range(24)]
    mapping: IdentityDict[list[int], int] = IdentityDict()
    members: IdentitySet[list[int]] = IdentitySet()
    values: dict[int, int] = {}

    for value in range(500):
        key = rng.choice(keys)
        if rng.randrange(3):
            mapping[key] = values[id(key)] = value
            members.add(key)
        else:
            mapping.pop(key, None)
            values.pop(id(key), None)
            members.discard(key)

        other = rng.choices(keys, k=rng.randrange(len(keys)))
        other_ids = set(map(id, other))
        assert [(id(key), value) for key, value in mapping.items()] == list(values.items())
        assert set(map(id, members)) == values.keys()
        assert members == mapping.keys()
        assert set(map(id, members.intersection(other))) == values.keys() & other_ids
        assert set(map(id, mapping.keys() ^ other)) == values.keys() ^ other_ids
