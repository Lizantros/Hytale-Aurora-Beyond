"""Horizons keeps a folder for each world: follow a client log like Hytale's."""
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP = '2026-01-01 10:00:00.0000|INFO|HytaleClient.Application.'
NET = '2026-01-01 10:00:00.0000|INFO|HytaleClient.Networking.'
OWNER = '11111111-2222-3333-4444-555555555555'
JOIN = [NET + 'PacketHandler|Received JoinWorldPacket ', APP + 'AppGameLoading|GameInstance.OnWorldJoined() ']


def solo(save):
    return [APP + f'AppStartup|Connecting to singleplayer world "{save}/"... ',
            NET + f'SingleplayerServer|SERVER - [ServerAuthManager] Singleplayer mode, owner: Me ({OWNER}) ']


def put(world, uuid=OWNER):
    return [NET + f"SingleplayerServer|SERVER - [INFO] [World|{world}] Adding player 'x' to world '{world}' at location null ({uuid}) "]


@unittest.skipUnless(shutil.which('cc'), 'needs cc')
class HorizonPlace(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.data = Path(folder.name)
        (self.data / 'Logs').mkdir()
        source = self.data / 'main.c'
        source.write_text('#include "horizon_place.h"\n#include <stdio.h>\nint main(int c,char**v){(void)c;hp_open(v[1]);'
                          'const HpPlace*p=hp_poll();printf("%d %d %d %u %s",p->known,p->ready,p->vague,p->visit,p->name);}')
        self.tool = self.data / 'main'
        subprocess.run(['cc', '-std=gnu11', '-I', ROOT / 'hook', source, ROOT / 'hook/horizon_place.c', '-o', self.tool], check=True)

    def save(self, name, uuid, world='default'):
        path = self.data / 'Saves' / name / 'universe/worlds' / world
        path.mkdir(parents=True, exist_ok=True)
        (path / 'config.json').write_text(json.dumps({'Version': 5, 'UUID': {'$binary': uuid, '$type': '04'}}, indent=2))

    def place(self, *parts):
        log = self.data / 'Logs/1_client.log'
        log.write_text('\n'.join(line for part in parts for line in part) + '\n')
        known, ready, vague, visit, name = subprocess.run([self.tool, log], capture_output=True, text=True, check=True).stdout.split(' ', 4)
        self.assertEqual(known, '1')
        return int(ready), int(vague), int(visit), name

    def test_solo_worlds_and_dimensions(self):
        self.save('A b', 'one==')
        first = self.place(solo('A b'), put('default'), JOIN)
        self.assertEqual(first[:3], (1, 0, 1))
        self.assertRegex(first[3], r'^solo-A_b-default-[0-9a-f]{8}$')
        self.assertEqual(self.place(solo('A b'), put('default'), JOIN), first)
        self.assertNotEqual(self.place(solo('A b'), put('cave'), JOIN)[3], first[3])
        self.assertNotEqual(self.place(solo('C'), put('default'), JOIN)[3], first[3])
        self.save('A b', 'two==')  # deleted, then made again under the same name
        self.assertNotEqual(self.place(solo('A b'), put('default'), JOIN)[3], first[3])

    def test_other_players_do_not_count(self):
        ready = self.place(solo('A'), put('default'), JOIN, put('cave', 'someone-else'), JOIN)
        self.assertIn('-default-', ready[3])

    def test_nothing_between_worlds(self):
        for on_the_way in (solo('B'), JOIN[:1], [APP + 'AppGameLoading|Connecting to server a.b:1 '],
                           [APP + 'Program|Changing from Stage InGame to MainMenu ']):
            self.assertEqual(self.place(solo('A'), put('default'), JOIN, on_the_way)[0], 0)

    def test_instances_and_servers_are_recognised_later(self):
        uuid = '4febccc7-99cc-4adc-910c-9edb9bd2b4c9'
        first = self.place(solo('A'), put('instance-Hub-' + uuid), JOIN)
        self.assertEqual(first[1], 1)
        self.assertEqual(first, self.place(solo('A'), put('instance-Hub-' + uuid[::-1].replace('-', 'a')[:8] + uuid[8:]), JOIN))
        server = self.place(solo('A'), put('default'), JOIN, [APP + 'AppGameLoading|Connecting to server play.example.com:5520 '], JOIN)
        self.assertEqual(server[:3], (1, 1, 2))
        self.assertRegex(server[3], r'^server-play_example_com_5520-[0-9a-f]{8}$')
        other = self.place([APP + 'AppGameLoading|Connecting to server play.example.com:5521 '], JOIN)
        self.assertNotEqual(server[3], other[3])


    def test_every_way_to_a_server(self):
        stage = lambda a, b: [APP + f'Program|Changing from Stage {a} to {b} ']
        leave, enter = stage('InGame', 'MainMenu'), stage('MainMenu', 'GameLoading')
        inside = stage('GameLoading', 'InGame')
        start = (solo('A'), enter, put('default'), JOIN, inside)
        names = {self.place(*start, leave, [APP + line], enter, JOIN, inside)[3] for line in (
            'AppGameLoading|Connecting to server a.example:1 ', 'AppMainMenu|Connecting to server a.example:1 ',
            'AppMainMenu|Connecting to multiplayer server "My server" at a.example:1... ')}
        self.assertEqual(len(names), 1, names)
        self.assertIn('server-a_example_1-', names.pop())
        # A way into a world that the log does not explain is not taken for the world before.
        self.assertEqual(self.place(*start, leave, enter, JOIN, inside)[0], 0)
        self.assertEqual(self.place(*start, stage('InGame', 'GameLoading'), JOIN, inside)[0], 0)


if __name__ == '__main__':
    unittest.main()
