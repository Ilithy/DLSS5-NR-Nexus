"""Protocol mocks and an optional owned-process native pipe interoperability test."""
from contextlib import redirect_stderr, redirect_stdout
import ctypes as C
from ctypes import wintypes as W
import importlib.util
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from project_temp import project_temporary_directory


SPEC = importlib.util.spec_from_file_location('dev_control', Path(__file__).resolve().parents[1] / 'tools/dev_control.py')
dev = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(dev)


def response(request, **changes):
    return dict(id=request['id'], ok=True, status='observed' if request['op'] == 'status' else 'applied',
                reason='ok', identity=dict(configuration_generation=1, config_epoch=2,
                                          settings_hash='settings', resolution_hash='resolution'),
                changes={}, state=dict(pid=42, process_created='123', settings={'NeuralUplift': False}), **changes)


class Transport:
    def __init__(self, action=None):
        self.requests, self.deadlines = [], []
        self.action = action or (lambda request: response(request))

    def exchange(self, payload, deadline):
        request = json.loads(payload)
        self.requests.append(request)
        self.deadlines.append(deadline)
        result = self.action(request)
        return result if isinstance(result, bytes) else json.dumps(result).encode()


class ClientTests(unittest.TestCase):
    def client(self, action=None, **kw):
        self.transport = Transport(action)
        return dev.Client(42, '123', transport=self.transport, identity_probe=lambda pid: '123', **kw)

    def test_spatial_status_is_opt_in(self):
        client = self.client()
        client.status(spatial=True)
        self.assertIs(self.transport.requests[-1]['spatial'], True)
        client.status()
        self.assertNotIn('spatial', self.transport.requests[-1])

    def test_status_and_typed_single_setting_have_distinct_ids_and_bound_deadlines(self):
        client = self.client()
        client.status()
        client.set('NeuralUplift', False)
        self.assertEqual([r['op'] for r in self.transport.requests], ['status', 'set'])
        self.assertIs(self.transport.requests[1]['value'], False)
        self.assertNotEqual(*[r['id'] for r in self.transport.requests])
        self.assertEqual(dev.NamedPipeTransport(42).path, r'\\.\pipe\nr-nexus-dev-42')

    def test_sr_output_marker_has_explicit_stage_and_read_only_default(self):
        client = self.client()
        client.sr_output_marker()
        for stage in ('sr', 'nr'):
            client.sr_output_marker('arm', stage=stage)
            client.sr_output_marker('stop')
        requests = self.transport.requests
        self.assertTrue(all(request['op'] == 'sr_output_marker' for request in requests))
        self.assertTrue(all('linear_white_scale' not in request for request in requests))
        self.assertEqual([(r['action'], r.get('stage')) for r in requests],
                         [('status', None), ('arm', 'sr'), ('stop', None), ('arm', 'nr'), ('stop', None)])
        for action, stage in [('arm', None), ('arm', 'other'), ('status', 'sr'), ('stop', 'nr'), ('unknown', None)]:
            with self.assertRaises(ValueError):
                client.sr_output_marker(action, stage=stage)
        self.assertEqual(len(requests), 5)

    def test_sr_marker_origin_requires_a_complete_nonnegative_pixel_pair(self):
        client = self.client()
        args = ['dev_control.py', '--pid', '42', '--process-created', '123', 'sr-output-marker', 'arm',
                '--stage', 'nr', '--x', '0', '--y', '128']
        with (mock.patch.object(dev, 'Client', return_value=client),
              mock.patch.object(sys, 'argv', args), redirect_stdout(io.StringIO())):
            self.assertEqual(dev.main(), 0)
        request = self.transport.requests[0]
        self.assertEqual((request['stage'], request['x'], request['y']), ('nr', 0, 128))
        for x, y in ((0, None), (None, 0), (-1, 0), (True, 0), (0.5, 0), (0, 1 << 32)):
            with self.subTest(x=x, y=y), self.assertRaises(ValueError):
                client.sr_output_marker('arm', stage='sr', x=x, y=y)
        for action in ('status', 'stop'):
            with self.assertRaises(ValueError):
                client.sr_output_marker(action, x=0, y=0)
        self.assertEqual(len(self.transport.requests), 1)

    def test_sr_marker_linear_white_scale_is_bounded_and_arm_only(self):
        client = self.client()
        for stage, scale in [('sr', 1 / 4096), ('nr', 1)]:
            client.sr_output_marker('arm', stage=stage, linear_white_scale=scale)
            self.assertEqual(self.transport.requests[-1]['linear_white_scale'], scale)
        for value in (0, -1, 1 / 4097, 1.0001, float('nan'), float('inf'), True, False, '0.5', []):
            with self.subTest(value=value), self.assertRaises(ValueError):
                client.sr_output_marker('arm', stage='sr', linear_white_scale=value)
        for action in ('status', 'stop'):
            with self.assertRaises(ValueError):
                client.sr_output_marker(action, linear_white_scale=0.5)
        args = ['dev_control.py', '--pid', '42', '--process-created', '123', 'sr-output-marker']
        with mock.patch.object(dev, 'Client', return_value=client), redirect_stdout(io.StringIO()):
            with mock.patch.object(sys, 'argv', args + ['arm', '--stage', 'nr', '--x', '0', '--y', '128',
                                                        '--linear-white-scale', '0.125']):
                self.assertEqual(dev.main(), 0)
            for invalid in (['stop'], ['status'], ['arm', '--stage', 'sr', '--linear-white-scale', 'inf']):
                argv = args + invalid + ([] if invalid[0] == 'arm' else ['--linear-white-scale', '1'])
                with mock.patch.object(sys, 'argv', argv), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    dev.main()
        self.assertEqual(len(self.transport.requests), 3)
        request = self.transport.requests[-1]
        self.assertEqual((request['linear_white_scale'], request['x'], request['y']), (0.125, 0, 128))

    def test_online_update_uses_production_commands_with_no_nr_setting_write(self):
        client = self.client()
        client.online_update()
        client.online_update('auto_check', enabled=False)
        client.online_update('download_directory', directory=r'D:\Downloads\更新')
        client.online_update('check')
        client.online_update('download')
        self.assertEqual([r['op'] for r in self.transport.requests], ['online_update'] * 5)
        self.assertIs(self.transport.requests[1]['enabled'], False)
        self.assertEqual(self.transport.requests[2]['directory'], r'D:\Downloads\更新')
        self.assertFalse(any('key' in r for r in self.transport.requests))

    def test_online_update_rejects_conflicting_fields_before_transport(self):
        client = self.client()
        for action, options in (('auto_check', {}), ('check', {'enabled': True}),
                                ('download_directory', {'directory': ''}),
                                ('download_directory', {'directory': 'bad\0path'}),
                                ('open_release', {'completed': True}), ('unknown', {})):
            with self.subTest(action=action, options=options), self.assertRaises(ValueError):
                client.online_update(action, **options)
        self.assertEqual(self.transport.requests, [])

    def test_upscaled_replay_cli_preserves_native_phases_and_arguments(self):
        output_directory = r'D:\Nexus\tmp\配对'
        phases = iter(('armed', 'complete', 'failed', 'rejected'))

        def capture_reply(request):
            status = next(phases)
            reason = {'failed': 'cancelled', 'rejected': 'invalid_or_unavailable_replay_request'}.get(status, '')
            return dict(id=request['id'], ok=status != 'rejected', status=status, reason=reason,
                        state=dict(pid=42, process_created='123'),
                        capture=dict(directory=output_directory, requested=24,
                                     recorded=24 if status == 'complete' else 0,
                                     saved=24 if status == 'complete' else 0, payload_bytes=0,
                                     status=status, reason=reason))

        client = self.client(capture_reply)
        args = ['dev_control.py', '--pid', '42', '--process-created', '123', 'upscaled-replay-capture']
        for action, extra, phase in (('arm', [output_directory, '--frames', '24'], 'armed'),
                                     ('status', [], 'complete'), ('cancel', [], 'failed'),
                                     ('arm', [output_directory, '--frames', '48'], 'rejected')):
            with (mock.patch.object(dev, 'Client', return_value=client),
                  mock.patch.object(sys, 'argv', [*args, action, *extra]),
                  redirect_stdout(io.StringIO()) as output, redirect_stderr(io.StringIO()) as errors):
                self.assertEqual(dev.main(), int(phase == 'rejected'))
            self.assertEqual(errors.getvalue(), '')
            reply = json.loads(output.getvalue())
            self.assertEqual(reply['status'], phase)
            self.assertEqual(reply['capture']['status'], phase)
        arm, status, cancel, rejected = self.transport.requests
        self.assertEqual([r['op'] for r in (arm, status, cancel, rejected)], ['upscaled_replay_capture'] * 4)
        self.assertEqual((arm['output_directory'], arm['frames']), (output_directory, 24))
        self.assertEqual((rejected['output_directory'], rejected['frames']), (output_directory, 48))
        self.assertEqual(set(status), {'id', 'op', 'action'})
        self.assertEqual(set(cancel), {'id', 'op', 'action'})
        self.assertEqual(len({r['id'] for r in self.transport.requests}), 4)

    def test_upscaled_replay_invalid_options_never_reach_pipe(self):
        client = self.client()
        for action, options in (('arm', {}), ('arm', {'output_directory': 'path', 'frames': 23}),
                                ('arm', {'output_directory': 'path', 'frames': True}),
                                ('arm', {'output_directory': 'bad\0path', 'frames': 24}),
                                ('cancel', {'frames': 24}), ('status', {'output_directory': 'path'}),
                                ('stop', {})):
            with self.subTest(action=action, options=options), self.assertRaises(ValueError):
                client.upscaled_replay_capture(action, **options)
        args = ['dev_control.py', '--pid', '42', '--process-created', '123', 'upscaled-replay-capture']
        with (mock.patch.object(dev, 'Client', return_value=client),
              mock.patch.object(sys, 'argv', [*args, 'status', '--frames', '24']),
              redirect_stdout(io.StringIO()) as output, redirect_stderr(io.StringIO()) as errors,
              self.assertRaises(SystemExit) as exit_info):
            dev.main()
        self.assertEqual(exit_info.exception.code, 2)
        self.assertIn('--frames requires upscaled-replay-capture arm', errors.getvalue())
        self.assertEqual(output.getvalue(), '')
        self.assertEqual(self.transport.requests, [])

    def test_upscaled_replay_lost_mutation_only_queries_original_id(self):
        def missing_receipt(request):
            if request['op'] == 'upscaled_replay_capture' and request['action'] == 'cancel':
                raise OSError('lost pipe reply')
            return response(request)

        client = self.client(missing_receipt)
        with self.assertRaises(dev.OutcomeUnknown) as lost:
            client.upscaled_replay_capture('cancel')
        cancel, query = self.transport.requests
        self.assertEqual(cancel['action'], 'cancel')
        self.assertEqual(query['op'], 'status')
        self.assertEqual(query['query_id'], cancel['id'])
        self.assertEqual(lost.exception.request_id, cancel['id'])
        self.assertEqual(*self.transport.deadlines)

    def test_compact_marker_replies_preserve_the_native_process_identity_contract(self):
        for action, accepted, status in (('arm', True, 'armed'), ('stop', True, 'stopped'),
                                         ('status', True, 'observed'), ('invalid', False, 'rejected')):
            with self.subTest(action=action):
                def compact(request):
                    return dict(id=request['id'], ok=accepted, status=status,
                                state=dict(pid=42, process_created='123'),
                                marker=dict(recorded=0, frame_limit=128, duration_ms=3000))
                client = self.client(compact)
                deadline = time.monotonic() + 1
                request = dict(id='marker-' + action, op='fg_output_marker', action=action)
                actual = (client._request(request, deadline) if action == 'status'
                          else client._mutation(request, deadline))
                self.assertEqual(actual['state'], dict(pid=42, process_created='123'))
                self.assertEqual(actual['ok'], accepted)
                self.assertEqual(actual['status'], status)
                self.assertEqual(self.transport.requests, [request])
                self.assertEqual(self.transport.deadlines, [deadline])
                self.assertNotIn('settings', actual['state'])

    def test_compact_marker_replies_reject_missing_or_mismatched_identity(self):
        identities = (None, {}, dict(pid=42), dict(pid=43, process_created='123'),
                      dict(pid=42, process_created='wrong'), dict(pid=True, process_created='123'))
        for accepted in (True, False):
            for identity in identities:
                with self.subTest(accepted=accepted, identity=identity):
                    def compact(request):
                        result = dict(id=request['id'], ok=accepted,
                                      status='observed' if accepted else 'rejected', marker={})
                        if identity is not None:
                            result['state'] = identity
                        return result
                    client = self.client(compact)
                    with self.assertRaisesRegex(dev.ProtocolError, 'process identity mismatch'):
                        client._request(dict(id='marker-identity', op='fg_output_marker', action='status'),
                                        time.monotonic() + 1)

    def test_confirmation_is_explicit_and_uses_exact_proposal_with_new_id(self):
        def proposal(request):
            result = response(request)
            if 'confirm' not in request:
                result.update(ok=False, status='confirmation_required', changes={'NRPasses': 2})
            return result
        client = self.client(proposal)
        self.assertEqual(client.set('NRHookPoint', 2)['status'], 'confirmation_required')
        self.assertEqual(len(self.transport.requests), 1)
        client.set('NRHookPoint', 2, confirm=True)
        initial, confirmed = self.transport.requests[-2:]
        self.assertNotEqual(initial['id'], confirmed['id'])
        self.assertEqual(confirmed['confirm'], dict(identity=response(initial)['identity'], changes={'NRPasses': 2}))
        self.assertEqual(self.transport.deadlines[-2], self.transport.deadlines[-1])

    def test_reset_nr_has_no_setting_or_confirmation_parameters(self):
        client = self.client()
        deadline = time.monotonic() + 1
        actual = client.reset_nr(deadline=deadline)
        self.assertEqual(self.transport.requests, [dict(id=actual['id'], op='reset_nr')])
        self.assertEqual(self.transport.deadlines, [deadline])
        for arguments in ({'key': 'NeuralUplift'}, {'value': True}, {'confirm': True}, {'mode': 1}):
            with self.subTest(arguments=arguments), self.assertRaises(TypeError):
                client.reset_nr(**arguments)
        with self.assertRaises(TypeError):
            client.reset_nr(True)
        self.assertEqual(len(self.transport.requests), 1)

    def test_lost_reset_receipt_only_queries_the_original_request(self):
        for recover in (True, False):
            with self.subTest(recover=recover):
                original = {}
                def action(request):
                    if request['op'] == 'reset_nr':
                        original.update(request)
                        raise OSError('synthetic reset response disconnect')
                    result = response(request)
                    result['receipt'] = dict(response(original), status='accepted') if recover else None
                    return result
                client = self.client(action)
                deadline = time.monotonic() + 1
                if recover:
                    actual = client.reset_nr(deadline=deadline)
                    self.assertEqual(actual['id'], original['id'])
                    self.assertEqual(actual['status'], 'accepted')
                else:
                    with self.assertRaises(dev.OutcomeUnknown) as error:
                        client.reset_nr(deadline=deadline)
                    self.assertEqual(error.exception.request_id, original['id'])
                self.assertEqual(self.transport.requests, [original,
                    dict(id=self.transport.requests[-1]['id'], op='status', query_id=original['id'])])
                self.assertEqual(self.transport.deadlines, [deadline, deadline])

    def test_adaptive_feature_experiment_has_a_dedicated_integer_request_and_shared_deadline(self):
        client = self.client()
        deadline = time.monotonic() + 1
        for mode in (0, 1, 2, 3):
            actual = client.adaptive_feature_experiment(mode, deadline=deadline)
            request = self.transport.requests[-1]
            self.assertEqual(request['op'], 'adaptive_feature_experiment')
            self.assertEqual(request['mode'], mode)
            self.assertEqual(actual['id'], request['id'])
            self.assertNotIn('key', request)
            self.assertNotIn('confirm', request)
        self.assertEqual(self.transport.deadlines, [deadline] * 4)
        self.assertEqual(len({request['id'] for request in self.transport.requests}), 4)

    def test_boolean_experiments_have_independent_requests_and_shared_deadlines(self):
        for operation in ('bridge_adaptive_experiment', 'edit_reuse_adaptive_experiment', 'edit_reuse_fg_experiment'):
            with self.subTest(operation=operation):
                client = self.client()
                deadline = time.monotonic() + 1
                for enabled in (True, False, True):
                    actual = getattr(client, operation)(enabled, deadline=deadline)
                    request = self.transport.requests[-1]
                    self.assertEqual(request['op'], operation)
                    self.assertIs(request['enabled'], enabled)
                    self.assertEqual(actual['id'], request['id'])
                    self.assertTrue({'mode', 'key', 'value', 'confirm'}.isdisjoint(request))
                self.assertEqual(self.transport.deadlines, [deadline] * 3)
                self.assertEqual(len({request['id'] for request in self.transport.requests}), 3)

    def test_boolean_experiments_reject_non_boolean_before_transport(self):
        for operation in ('bridge_adaptive_experiment', 'edit_reuse_adaptive_experiment', 'edit_reuse_fg_experiment'):
            client = self.client()
            for enabled in (0, 1, -1, 1.0, 'true', None):
                with self.subTest(operation=operation, enabled=enabled), self.assertRaises(ValueError):
                    getattr(client, operation)(enabled)
            self.assertEqual(self.transport.requests, [])

    def test_lost_experiment_receipt_queries_without_replaying_or_claiming_activation(self):
        for operation in ('bridge_adaptive_experiment', 'edit_reuse_adaptive_experiment', 'edit_reuse_fg_experiment'):
            with self.subTest(operation=operation):
                original = {}
                evidence_key = operation.removesuffix('_experiment') + '_evidence'
                def action(request):
                    if request['op'] == operation:
                        original.update(request)
                        raise OSError('synthetic experiment response disconnect')
                    result = response(request)
                    receipt = response(original)
                    receipt['state']['experiments'] = {operation: True, evidence_key: 'requested_enabled_not_activation'}
                    receipt['identity']['experiments'] = {operation: True}
                    result['receipt'] = receipt
                    return result
                client = self.client(action)
                actual = getattr(client, operation)(True)
                self.assertEqual(actual['id'], original['id'])
                self.assertTrue(actual['state']['experiments'][operation])
                self.assertEqual(actual['state']['experiments'][evidence_key], 'requested_enabled_not_activation')
                self.assertNotIn('active', actual['state']['experiments'])
                self.assertEqual([request['op'] for request in self.transport.requests], [operation, 'status'])
                self.assertEqual(self.transport.requests[1]['query_id'], original['id'])
                self.assertEqual(self.transport.deadlines[0], self.transport.deadlines[1])

    def test_experiment_admission_rejection_is_returned_without_retry(self):
        for operation in ('bridge_adaptive_experiment', 'edit_reuse_adaptive_experiment', 'edit_reuse_fg_experiment'):
            for reason in ('configuration_busy', 'runtime_busy', 'nr_running', 'resources_not_released'):
                with self.subTest(operation=operation, reason=reason):
                    client = self.client(lambda request: dict(response(request), ok=False, status='rejected', reason=reason))
                    actual = getattr(client, operation)(False)
                    self.assertFalse(actual['ok'])
                    self.assertEqual(actual['reason'], reason)
                    self.assertEqual(len(self.transport.requests), 1)

    def test_inline_restore_roi_freezes_directory_without_setting_or_confirmation(self):
        client = self.client()
        directory = r'D:\workspace\RenoDX-DLSSNR-Nexus\tmp\mafia-same-frame-roi\capture-42'
        deadline = time.monotonic() + 1
        actual = client.inline_restore_roi(directory, deadline=deadline)
        request = self.transport.requests[0]
        self.assertEqual(request['op'], 'inline_restore_roi')
        self.assertEqual(request['output_directory'], directory)
        self.assertEqual(actual['id'], request['id'])
        self.assertNotIn('tail_frames', request)
        self.assertNotIn('key', request)
        self.assertNotIn('confirm', request)
        self.assertEqual(self.transport.deadlines, [deadline])

    def test_inline_restore_roi_sends_only_a_bounded_tail_count(self):
        client = self.client()
        for invalid_count in (True, 0, 1, 49, 2.5):
            with self.assertRaises(ValueError):
                client.inline_restore_roi(r'D:\capture', tail_frames=invalid_count)
        self.assertEqual(self.transport.requests, [])
        client.inline_restore_roi(r'D:\capture', tail_frames=48)
        self.assertEqual(self.transport.requests[0]['tail_frames'], 48)

    def test_inline_restore_roi_rejects_missing_directory_before_transport(self):
        client = self.client()
        for directory in (None, '', '   ', 42, True):
            with self.subTest(directory=directory), self.assertRaises(ValueError):
                client.inline_restore_roi(directory)
        self.assertEqual(self.transport.requests, [])

    def test_lost_inline_capture_receipt_is_queried_without_arming_twice(self):
        original = {}
        def action(request):
            if request['op'] == 'inline_restore_roi':
                original.update(request)
                raise OSError('synthetic capture response disconnect')
            result = response(request)
            result['receipt'] = dict(response(original), status='armed')
            return result
        client = self.client(action)
        actual = client.inline_restore_roi(r'D:\capture')
        self.assertEqual(actual['status'], 'armed')
        self.assertEqual(actual['id'], original['id'])
        self.assertEqual([r['op'] for r in self.transport.requests], ['inline_restore_roi', 'status'])
        self.assertEqual(self.transport.requests[1]['query_id'], original['id'])
        self.assertEqual(self.transport.deadlines[0], self.transport.deadlines[1])

    def test_adaptive_feature_experiment_rejects_invalid_modes_without_transport(self):
        client = self.client()
        for mode in (True, False, -1, 4, 1.0, '2', None):
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                client.adaptive_feature_experiment(mode)
        self.assertEqual(self.transport.requests, [])

    def test_lost_experiment_receipt_is_queried_without_replaying_the_operation(self):
        original = {}
        def action(request):
            if request['op'] == 'adaptive_feature_experiment':
                original.update(request)
                raise OSError('synthetic experiment response disconnect')
            result = response(request)
            result['state']['experiments'] = dict(adaptive_feature_mode=2, evidence='requested_mode_not_activation')
            result['receipt'] = response(original)
            result['receipt']['state']['experiments'] = result['state']['experiments']
            return result
        client = self.client(action)
        actual = client.adaptive_feature_experiment(2)
        self.assertEqual(actual['id'], original['id'])
        self.assertEqual(actual['state']['experiments']['adaptive_feature_mode'], 2)
        self.assertEqual([request['op'] for request in self.transport.requests], ['adaptive_feature_experiment', 'status'])
        self.assertEqual(self.transport.requests[1]['query_id'], original['id'])
        self.assertEqual(self.transport.deadlines[0], self.transport.deadlines[1])

    def test_transport_failure_queries_receipt_without_replaying_mutation(self):
        original = {}
        def action(request):
            if request['op'] == 'set':
                original.update(request)
                raise OSError('synthetic disconnected after write')
            result = response(request)
            result['receipt'] = response(original)
            return result
        client = self.client(action)
        self.assertEqual(client.set('NeuralUplift', False)['id'], original['id'])
        self.assertEqual([r['op'] for r in self.transport.requests], ['set', 'status'])
        self.assertEqual(self.transport.requests[1]['query_id'], original['id'])

    def test_unresolved_outcome_is_explicit_and_never_retried(self):
        def action(request):
            if request['op'] == 'set':
                raise OSError('synthetic disconnect')
            result = response(request)
            result['receipt'] = None
            return result
        client = self.client(action)
        with self.assertRaises(dev.OutcomeUnknown) as error:
            client.set('NeuralUplift', True)
        self.assertEqual(error.exception.request_id, self.transport.requests[0]['id'])
        self.assertEqual([r['op'] for r in self.transport.requests], ['set', 'status'])

    def test_server_outcome_unknown_queries_without_resending(self):
        def action(request):
            result = response(request)
            result['status'] = 'outcome_unknown' if request['op'] == 'set' else 'observed'
            return result
        client = self.client(action)
        with self.assertRaises(dev.OutcomeUnknown):
            client.set('NRPasses', 2, confirm=True)
        self.assertEqual([r['op'] for r in self.transport.requests], ['set', 'status'])

    def test_stateless_known_transport_error_is_returned_without_identity_misclassification(self):
        def action(request):
            return dict(id=request['id'], ok=False, status='error', code='transport_invalid_frame')
        client = self.client(action)
        client.identity_probe = mock.Mock(return_value='123')
        for actual in (client.status(), client.set('NeuralUplift', False)):
            self.assertEqual(actual['code'], 'transport_invalid_frame')
            self.assertEqual(actual['status'], 'error')
            self.assertNotIn('state', actual)
        self.assertEqual([r['op'] for r in self.transport.requests], ['status', 'set'])
        self.assertEqual(client.identity_probe.call_count, 4)

    def test_stateless_transport_unknown_only_queries_original_receipt(self):
        def action(request):
            if request['op'] == 'set':
                return dict(id=request['id'], ok=False, status='outcome_unknown', code='transport_timeout')
            return dict(response(request), receipt=None)
        client = self.client(action)
        with self.assertRaisesRegex(dev.OutcomeUnknown, 'transport_timeout'):
            client.set('NeuralUplift', True)
        self.assertEqual([r['op'] for r in self.transport.requests], ['set', 'status'])
        self.assertEqual(self.transport.requests[1]['query_id'], self.transport.requests[0]['id'])

    def test_process_pid_creation_and_request_id_are_bound(self):
        for key, value in (('pid', 43), ('pid', True), ('process_created', '124'), ('process_created', 123)):
            def wrong(request):
                result = response(request)
                result['state'][key] = value
                return result
            with self.subTest(key=key, value=value), self.assertRaises(dev.ProtocolError):
                self.client(wrong).status()
        client = self.client(lambda request: dict(response(request), id='wrong'))
        with self.assertRaises(dev.ProtocolError):
            client.status()
        client.identity_probe = lambda pid: '124'
        with self.assertRaisesRegex(dev.ProtocolError, 'creation'):
            client.status()
        self.assertEqual(len(self.transport.requests), 1)

    def test_wire_limits_invalid_json_and_expired_deadline_are_rejected(self):
        for value in (b'{' , b'\xff', b'NaN', b'x' * (dev.MAX_BYTES + 1)):
            with self.subTest(value=value[:8]), self.assertRaises(dev.ProtocolError):
                self.client(lambda request: value).status()
        client = self.client()
        with self.assertRaises(dev.ProtocolError):
            client._request(dict(id='x', op='set', value='a' * dev.MAX_BYTES), time.monotonic() + 1)
        self.assertEqual(self.transport.requests, [])
        with self.assertRaises(TimeoutError):
            client.status(deadline=time.monotonic() - 1)
        self.assertEqual(self.transport.requests, [])

    def test_settings_assignment_is_only_configuration_evidence(self):
        state = self.client().set('NeuralUplift', False)['state']
        self.assertNotIn('gpu_completed', state)
        self.assertNotIn('actual_stage', state)

    def test_busy_status_retries_only_reads_under_one_deadline(self):
        calls = []
        def action(request):
            calls.append(request)
            result = response(request)
            if len(calls) <= 2:
                result['state'].update(available=False,
                    reason='runtime_busy' if len(calls) == 1 else 'configuration_changed')
                del result['state']['settings']
            return result
        client = self.client(action)
        deadline = time.monotonic() + 1
        with mock.patch.object(dev.time, 'sleep'):
            actual = client.status(query_id='original', deadline=deadline)
        self.assertIn('settings', actual['state'])
        self.assertEqual(len(calls), 3)
        self.assertTrue(all(r['op'] == 'status' and r['query_id'] == 'original' for r in calls))
        self.assertEqual(self.transport.deadlines, [deadline] * 3)

    def test_busy_status_remains_bounded(self):
        clock = [1.0]
        def action(request):
            result = response(request)
            result['state'].update(available=False, reason='runtime_busy')
            return result
        client = self.client(action)
        with mock.patch.object(dev.time, 'monotonic', side_effect=lambda: clock[0]), \
                mock.patch.object(dev.time, 'sleep', side_effect=lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            with self.assertRaises(TimeoutError):
                client.status(deadline=1.05)
        self.assertLessEqual(len(self.transport.requests), 4)


class JournalCliTests(unittest.TestCase):
    def test_reset_cli_uses_the_real_client_encoding_and_rejects_extra_parameters(self):
        original_client = dev.Client
        transport = Transport(lambda request: dict(response(request), status='accepted'))

        def client(pid, created, **kwargs):
            return original_client(pid, created, transport=transport, identity_probe=lambda _: '123', **kwargs)

        base = ['dev_control.py', '--pid', '42', '--process-created', '123']
        with mock.patch.object(sys, 'argv', base + ['reset-nr']), \
                mock.patch.object(dev, 'Client', side_effect=client), mock.patch('builtins.print'):
            self.assertEqual(dev.main(), 0)
        self.assertEqual(transport.requests, [dict(id=transport.requests[0]['id'], op='reset_nr')])
        transport.requests.clear()
        for extra in (['NeuralUplift'], ['NeuralUplift', 'true'], [''], ['--confirm'],
                      ['--query-id', 'original'], ['--tail-frames', '2']):
            with self.subTest(extra=extra), mock.patch.object(sys, 'argv', base + ['reset-nr'] + extra), \
                    mock.patch.object(dev, 'Client', side_effect=client), mock.patch.object(sys, 'stderr'), \
                    self.assertRaises(SystemExit) as error:
                dev.main()
            self.assertEqual(error.exception.code, 2)
        self.assertEqual(transport.requests, [])

    def observe_timeout(self, action, clock=None):
        original_client = dev.Client
        transport = Transport(action)

        def client(pid, created, **kwargs):
            return original_client(pid, created, transport=transport,
                                   identity_probe=lambda _: '123', **kwargs)

        with project_temporary_directory() as directory:
            path = Path(directory) / 'journal.jsonl'
            argv = ['dev_control.py', '--pid', '42', '--process-created', '123',
                    '--timeout', '.05', '--journal', str(path), 'status']
            with mock.patch.object(sys, 'argv', argv), mock.patch.object(dev, 'Client', side_effect=client):
                if clock is None:
                    with self.assertRaises(TimeoutError):
                        dev.main()
                else:
                    with mock.patch.object(dev.time, 'monotonic', side_effect=lambda: clock[0]), \
                            mock.patch.object(dev.time, 'sleep', side_effect=lambda s: clock.__setitem__(0, clock[0] + s)):
                        with self.assertRaises(TimeoutError):
                            dev.main()
            return [json.loads(line) for line in path.read_text(encoding='utf-8').splitlines()]

    def test_busy_receipts_survive_final_status_timeout(self):
        def busy(request):
            result = response(request)
            result['state'].update(available=False, reason='runtime_busy')
            return result

        entries = self.observe_timeout(busy, [1.0])
        receipts = [entry for entry in entries if entry['kind'] == 'dev_control_receipt']
        self.assertGreater(len(receipts), 0)
        self.assertTrue(all(entry['response']['state']['reason'] == 'runtime_busy' for entry in receipts))
        self.assertEqual(entries[-1]['kind'], 'dev_control_error')
        self.assertEqual(entries[-1]['error'], 'Development control deadline expired')
        self.assertIn('status', entries[-1]['traceback'])
        self.assertTrue(all(entry['time'].endswith('+00:00') for entry in entries))

    def test_transport_timeout_is_distinct_from_received_busy_replies(self):
        def stalled(_):
            raise TimeoutError('Development pipe I/O deadline expired')

        entries = self.observe_timeout(stalled)
        self.assertEqual([entry['kind'] for entry in entries], ['dev_control_request', 'dev_control_error'])
        self.assertEqual(entries[-1]['error'], 'Development pipe I/O deadline expired')
        self.assertIn('exchange', entries[-1]['traceback'])
        self.assertEqual(entries[-1]['pid'], 42)


class FakeKernel:
    """Overlapped API mock with deliberately partial stream reads and writes."""
    def __init__(self, reply=b'{}', pending=False, server=42, read_pending=False):
        self.input = bytearray(struct.pack('<I', len(reply)) + reply)
        self.output, self.waits, self.closed = bytearray(), [], []
        self.pending, self.server, self.cancelled = pending, server, False
        self.read_pending = read_pending

    def CreateFileW(self, *args):
        self.open_flags = args[5]
        return 7

    def CreateEventW(self, *args):
        return 8

    def GetNamedPipeServerProcessId(self, handle, pid):
        C.cast(pid, C.POINTER(W.ULONG))[0] = self.server
        return True

    def WriteFile(self, handle, buffer, count, done, operation):
        if self.pending:
            C.set_last_error(997)
            return False
        count = min(count, 3)
        self.output.extend(C.string_at(buffer, count))
        C.cast(done, C.POINTER(W.DWORD))[0] = count
        return True

    def ReadFile(self, handle, buffer, count, done, operation):
        if self.read_pending:
            C.set_last_error(997)
            return False
        count = min(count, 2, len(self.input))
        chunk = bytes(self.input[:count])
        del self.input[:count]
        C.memmove(buffer, chunk, count)
        C.cast(done, C.POINTER(W.DWORD))[0] = count
        return True

    def WaitForSingleObject(self, handle, timeout):
        self.waits.append(timeout)
        return 0x102 if self.pending or self.read_pending else 0

    def CancelIoEx(self, *args):
        self.cancelled = True
        return True

    def CloseHandle(self, handle):
        self.closed.append(handle)


class NativeTransportMockTests(unittest.TestCase):
    def tearDown(self):
        dev._pending.clear()

    def test_partial_stream_framing_and_overlapped_flag(self):
        native = FakeKernel(b'{"ok":true}')
        with mock.patch.object(dev, '_kernel', return_value=native):
            self.assertEqual(dev.NamedPipeTransport(42).exchange(b'{}', time.monotonic() + 1), b'{"ok":true}')
        self.assertEqual(native.output, struct.pack('<I', 2) + b'{}')
        self.assertEqual(native.open_flags, 0x40000000)
        self.assertIn(7, native.closed)

    def test_reset_nr_encodes_one_parameterless_native_mutation(self):
        reply = dict(id='reset-wire', ok=True, status='accepted', reason='nr_reset_requested',
                     evidence='reset_requested_not_model_or_gpu_completion',
                     configuration_generation_before=7, configuration_generation_after=8,
                     state=dict(pid=42, process_created='123'))
        native = FakeKernel(json.dumps(reply).encode())
        client = dev.Client(42, '123', identity_probe=lambda _: '123')
        with mock.patch.object(dev, '_kernel', return_value=native), \
                mock.patch.object(dev.uuid, 'uuid4', return_value='reset-wire'):
            self.assertEqual(client.reset_nr(), reply)
        payload = b'{"id":"reset-wire","op":"reset_nr"}'
        self.assertEqual(native.output, struct.pack('<I', len(payload)) + payload)

    def test_read_size_cap_and_wrong_server_pid_are_rejected(self):
        native = FakeKernel()
        native.input = bytearray(struct.pack('<I', dev.MAX_BYTES + 1))
        with mock.patch.object(dev, '_kernel', return_value=native), self.assertRaisesRegex(dev.ProtocolError, 'length'):
            dev.NamedPipeTransport(42).exchange(b'{}', time.monotonic() + 1)
        native = FakeKernel(server=43)
        with mock.patch.object(dev, '_kernel', return_value=native), self.assertRaisesRegex(dev.ProtocolError, 'PID'):
            dev.NamedPipeTransport(42).exchange(b'{}', time.monotonic() + 1)
        self.assertEqual(native.output, b'')

    def test_pending_timeout_cancels_and_keeps_native_storage_alive_without_waiting(self):
        for mode in ('read', 'write'):
            dev._pending.clear()
            native = FakeKernel(pending=mode == 'write', read_pending=mode == 'read')
            # Keep the 100ms boundary exact; uptime + .1 can round above .1
            # on Windows' coarse monotonic clock before ceil converts to ms.
            with self.subTest(mode=mode), mock.patch.object(dev, '_kernel', return_value=native), \
                    mock.patch.object(dev.time, 'monotonic', return_value=0.), self.assertRaises(TimeoutError):
                dev.NamedPipeTransport(42).exchange(b'{}', .1)
            self.assertTrue(native.cancelled)
            self.assertTrue(all(0 <= wait <= 100 for wait in native.waits))
            self.assertEqual(len(dev._pending), 1)
            self.assertNotIn(7, native.closed)

    def test_busy_connect_wait_is_bounded_and_never_uses_synchronous_read_write(self):
        native = FakeKernel()
        def busy(*args):
            C.set_last_error(231)
            return C.c_void_p(-1).value
        def wait(path, milliseconds):
            native.waits.append(milliseconds)
            C.set_last_error(121)
            return False
        native.CreateFileW = busy
        native.WaitNamedPipeW = wait
        with mock.patch.object(dev, '_kernel', return_value=native), \
                mock.patch.object(dev.time, 'monotonic', return_value=0.), self.assertRaises(OSError):
            dev.NamedPipeTransport(42).exchange(b'{}', .1)
        self.assertEqual(native.output, b'')
        self.assertTrue(all(0 < wait <= 100 for wait in native.waits))

    def test_missing_instance_handover_connects_and_writes_the_request_once(self):
        native = FakeKernel(b'{"ok":true}')
        original_open = native.CreateFileW
        attempts = []
        def open_after_handover(*args):
            attempts.append(args)
            if len(attempts) <= 2:
                C.set_last_error(2)
                return C.c_void_p(-1).value
            return original_open(*args)
        native.CreateFileW = open_after_handover
        with mock.patch.object(dev, '_kernel', return_value=native), mock.patch.object(dev.time, 'sleep') as pause:
            actual = dev.NamedPipeTransport(42).exchange(b'{"op":"set"}', time.monotonic() + 1)
        self.assertEqual(actual, b'{"ok":true}')
        self.assertEqual(len(attempts), 3)
        self.assertEqual(native.output, struct.pack('<I', 12) + b'{"op":"set"}')
        self.assertEqual(pause.call_count, 2)
        self.assertTrue(all(0 < call.args[0] <= .01 for call in pause.call_args_list))

    def test_missing_endpoint_stops_at_original_deadline_without_sending(self):
        native = FakeKernel()
        clock = [10.0]
        attempts = []
        def missing(*args):
            attempts.append(args)
            C.set_last_error(2)
            return C.c_void_p(-1).value
        native.CreateFileW = missing
        with mock.patch.object(dev, '_kernel', return_value=native), \
                mock.patch.object(dev.time, 'monotonic', side_effect=lambda: clock[0]), \
                mock.patch.object(dev.time, 'sleep', side_effect=lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            with self.assertRaisesRegex(TimeoutError, 'deadline expired'):
                dev.NamedPipeTransport(42).exchange(b'{"op":"set"}', 10.025)
        self.assertEqual(native.output, b'')
        self.assertEqual(native.closed, [])
        self.assertEqual(len(attempts), 3)
        self.assertEqual(clock[0], 10.025)

    def test_busy_instance_disappearing_during_wait_retries_connection_only(self):
        native = FakeKernel()
        original_open = native.CreateFileW
        attempts = []
        def open_after_wait(*args):
            attempts.append(args)
            if len(attempts) == 1:
                C.set_last_error(231)
                return C.c_void_p(-1).value
            return original_open(*args)
        def disappear(path, milliseconds):
            C.set_last_error(2)
            return False
        native.CreateFileW, native.WaitNamedPipeW = open_after_wait, disappear
        with mock.patch.object(dev, '_kernel', return_value=native), mock.patch.object(dev.time, 'sleep'):
            self.assertEqual(dev.NamedPipeTransport(42).exchange(b'{}', time.monotonic() + 1), b'{}')
        self.assertEqual(native.output, struct.pack('<I', 2) + b'{}')
        self.assertEqual(len(attempts), 2)


@unittest.skipUnless(os.environ.get('NR_NEXUS_PIPE_FIXTURE'), 'Set NR_NEXUS_PIPE_FIXTURE to the bounded C++ CPU fixture')
class NativePipeTest(unittest.TestCase):
    def test_python_client_matches_native_transport(self):
        fixture = Path(os.environ['NR_NEXUS_PIPE_FIXTURE']).resolve(strict=True)
        process = subprocess.Popen([str(fixture), '--client-fixture', '2000'], cwd=fixture.parent,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding='utf-8')
        try:
            identity = json.loads(process.stdout.readline())
            self.assertEqual(identity['pid'], process.pid)
            client = dev.Client(process.pid, identity['process_created'])
            self.assertEqual(client.status()['state']['settings']['NeuralUplift'], False)
            enabled = client.set('NeuralUplift', True)
            self.assertTrue(enabled['ok'])
            self.assertTrue(client.status()['state']['settings']['NeuralUplift'])
            self.assertEqual(client.status(query_id=enabled['id'])['receipt'], enabled)
            changed = client.set('NRHookPoint', 1)
            self.assertTrue(changed['ok'])
            self.assertEqual(client.status()['state']['settings']['NRHookPoint'], 1)
            self.assertTrue(client.set('NeuralUplift', False)['ok'])
            self.assertFalse(client.status()['state']['settings']['NeuralUplift'])
            _, errors = process.communicate(timeout=5)
            self.assertEqual(process.returncode, 0, errors)
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)


if __name__ == '__main__':
    unittest.main()
