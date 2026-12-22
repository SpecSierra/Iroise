"""The engine and our front end for it (ui/SFOS), driven over the embedding protocol as the interface drives them.

These test what the engine's own tests cannot: what our front end makes of a finger (taps, drags, flicks), and what
it tells the interface (loads, history, dialogs, downloads, fullscreen, crashes). Run with scripts/test-front-end.sh.
"""

import json
import os
import signal
import time
import unittest
import zipfile

from embed import Engine, Server, constant, page


class EngineTest(unittest.TestCase):
    settings = None

    def setUp(self):
        self.engine = Engine(settings=self.settings)

    def tearDown(self):
        self.engine.close()
        # Each test's engine log and messages, for the CI's results.
        if os.environ.get('IROISE_TEST_LOGS'):
            os.makedirs(os.environ['IROISE_TEST_LOGS'], exist_ok=True)
            with open(os.path.join(os.environ['IROISE_TEST_LOGS'], self.id() + '.log'), 'w') as log:
                log.write(self.engine.log())
                log.write('\n--- messages ---\n' + '\n'.join(map(repr, self.engine.messages)))
        self.engine.remove()

    # Device pixels: twice CSS pixels (Engine.SCALE).
    middle = (Engine.WIDTH / 2, Engine.HEIGHT / 2)


class Loading(EngineTest):
    def test_a_load_reports_its_url_title_and_end(self):
        self.engine.load(page('one.html'))
        self.engine.wait_for('TITLE', lambda message: message.text == 'One')
        self.assertEqual(self.engine.eval('document.title'), 'One')

    def test_history_goes_back_and_forward(self):
        self.engine.load(page('one.html'))
        self.engine.load(page('two.html'))
        self.engine.wait_for('HISTORY', lambda message: message.a == 1 and message.b == 0)
        # NB: A traversal tells the history before the URL.
        self.engine.send('GO_BACK')
        self.engine.wait_for('HISTORY', lambda message: message.a == 0 and message.b == 1)
        self.engine.wait_for('URL', lambda message: message.text.endswith('one.html'))
        self.engine.send('GO_FORWARD')
        self.engine.wait_for('HISTORY', lambda message: message.a == 1 and message.b == 0)
        self.engine.wait_for('URL', lambda message: message.text.endswith('two.html'))

    def test_a_page_message_reaches_the_interface(self):
        self.engine.load(page('message.html'))
        self.engine.wait_for('PAGE_MESSAGE', lambda message: message.text == 'hello from the page')

    def test_a_frame_from_another_site_cannot_post_a_page_message(self):
        # NB: The interface trusts page messages a little (logins, selections): only the tab's own document may
        #     post them, never an advert in a frame. Upstream relays the top document's console only.
        server = Server()
        try:
            self.engine.load(server.url('frame-message.html'))
            self.engine.wait_for('PAGE_MESSAGE', lambda message: message.text == 'the frame ran')
            self.engine.pump(1)
            self.assertFalse(self.engine.received('PAGE_MESSAGE', lambda message: message.text == 'hello from a frame'))
        finally:
            server.close()


class Taps(EngineTest):
    def test_a_tap_follows_a_link(self):
        self.engine.load(page('link.html'))
        self.engine.tap(*self.middle)
        self.engine.wait_for('URL', lambda message: message.text.endswith('two.html'))

    def test_a_tap_is_touch_then_mouse_events_once(self):
        self.engine.load(page('events.html'))
        self.engine.tap(*self.middle)
        self.assertEqual(self.engine.eval('order'), [
            'pointerdown:touch', 'touchstart', 'pointerup:touch', 'touchend', 'mousedown', 'mouseup', 'click:touch'])

    def test_a_cancelled_touchend_is_no_click(self):
        self.engine.load(page('events.html#cancel-touchend'))
        self.engine.tap(*self.middle)
        self.assertEqual(self.engine.eval('order'), ['pointerdown:touch', 'touchstart', 'pointerup:touch', 'touchend'])

    def test_a_tap_on_a_text_field_brings_the_keyboard_and_takes_text(self):
        self.engine.load(page('input.html'))
        self.engine.tap(Engine.WIDTH / 2, Engine.HEIGHT / 4)
        self.engine.wait_for('TEXT_INPUT', lambda message: message.a == 1)
        self.engine.send('COMMIT_TEXT', text='Iroise')
        self.engine.pump(0.3)
        self.assertEqual(self.engine.eval('field.value'), 'Iroise')

    def test_a_tap_beside_a_field_takes_its_focus_and_the_keyboard(self):
        self.engine.load(page('input.html'))
        self.engine.tap(Engine.WIDTH / 2, Engine.HEIGHT / 4)
        self.engine.wait_for('TEXT_INPUT', lambda message: message.a == 1)
        # The field fills the upper half; below it there is nothing.
        self.engine.tap(Engine.WIDTH / 2, Engine.HEIGHT * 3 / 4)
        self.engine.wait_for('TEXT_INPUT', lambda message: message.a == 0)
        self.assertEqual(self.engine.eval('document.activeElement.tagName'), 'BODY')

    def assert_a_tap_brings_the_keyboard(self, kind):
        self.engine.load(page('input.html#' + kind))
        self.engine.tap(Engine.WIDTH / 2, Engine.HEIGHT / 4)
        self.engine.wait_for('TEXT_INPUT', lambda message: message.a == 1)
        self.assertEqual(self.engine.eval('field.type'), kind)

    # Fields whose cursor position pages may not read (selectionStart is null).
    def test_a_tap_on_an_email_field_brings_the_keyboard(self):
        self.assert_a_tap_brings_the_keyboard('email')

    def test_a_tap_on_a_number_field_brings_the_keyboard(self):
        self.assert_a_tap_brings_the_keyboard('number')


class Scrolling(EngineTest):
    def scroll_y(self):
        return self.engine.eval('scrollY')

    def test_a_drag_scrolls_with_the_finger(self):
        self.engine.load(page('tall.html'))
        self.engine.drag((540, 1600), (540, 600), seconds=0.6, then=1)
        # 1000 device pixels are 500 CSS pixels; what a fling adds on top of that is not the point here.
        self.assertGreaterEqual(self.scroll_y(), 400)
        self.assertGreater(self.engine.eval('pointers.cancel'), 0, 'a scroll cancels the touch\'s pointer')

    def test_a_flick_goes_on_after_the_finger_lifts(self):
        self.engine.load(page('tall.html'))
        self.engine.drag((540, 1600), (540, 1000), seconds=0.08, steps=8, then=0)
        at_lift = self.scroll_y()
        self.engine.pump(1.5)
        self.assertGreater(self.scroll_y(), at_lift + 50, f'it stopped at {at_lift}')

    def test_touch_action_none_keeps_the_finger_the_pages(self):
        self.engine.load(page('tall.html#touch-action-none'))
        self.engine.drag((540, 1600), (540, 600), seconds=0.6)
        self.assertEqual(self.scroll_y(), 0)
        self.assertEqual(self.engine.eval('pointers.cancel'), 0)
        self.assertGreater(self.engine.eval('pointers.move'), 5)

    def test_a_cancelled_touchmove_keeps_the_finger_the_pages(self):
        self.engine.load(page('tall.html#touchmove-cancelled'))
        self.engine.drag((540, 1600), (540, 600), seconds=0.6, then=1.5)
        self.assertEqual(self.scroll_y(), 0)

    def test_a_flick_the_page_cancelled_does_not_fling(self):
        # The compositor flings by the speed of a gesture's steps, whether or not the page let them scroll.
        self.engine.load(page('tall.html#touchmove-cancelled-on-an-element'))
        self.engine.drag((540, 1600), (540, 1000), seconds=0.1, steps=8, then=1.5)
        self.assertEqual(self.scroll_y(), 0)
        self.assertEqual(self.engine.eval('pointers.cancel'), 0)


class Dialogs(EngineTest):
    def test_confirm_asks_the_interface_and_takes_its_answer(self):
        self.engine.load(page('dialog.html'))
        self.engine.tap(*self.middle)
        dialog = self.engine.wait_for('DIALOG')
        self.assertEqual(json.loads(dialog.text)['message'], 'Proceed?')
        self.engine.send('DIALOG_CLOSED', a=1, b=dialog.a)
        self.engine.pump(0.3)
        self.assertIs(self.engine.eval('window.answer'), True)


class Fullscreen(EngineTest):
    def test_fullscreen_is_reported_and_left_from_the_interface(self):
        self.engine.load(page('fullscreen.html'))
        self.engine.tap(*self.middle)
        self.engine.wait_for('FULLSCREEN', lambda message: message.a == 1)
        self.engine.send('EXIT_FULLSCREEN')
        self.engine.wait_for('FULLSCREEN', lambda message: message.a == 0)


class Downloads(EngineTest):
    def setUp(self):
        super().setUp()
        self.server = Server()

    def tearDown(self):
        self.server.close()
        super().tearDown()

    def test_a_tapped_download_link_saves_the_file(self):
        self.engine.load(self.server.url('download.html'))
        self.engine.tap(*self.middle)
        done = self.engine.wait_for('DOWNLOAD', lambda message: message.b != 0, timeout=30)
        self.assertEqual(done.b, 1, f'download ended as {done}')
        path = json.loads(done.text)['path']
        with open(path, 'rb') as file, open(os.path.join(os.path.dirname(__file__), 'pages', 'file.bin'), 'rb') as original:
            self.assertEqual(file.read(), original.read())


class Extensions(EngineTest):
    # NB: The test's package is not signed, which upstream refuses unless told otherwise.
    settings = {'configVariables': {'extensions.allow_unsigned': True}}

    def setUp(self):
        super().setUp()
        self.server = Server()

    def tearDown(self):
        self.server.close()
        super().tearDown()

    def package(self):
        """A packed extension whose content script marks the pages it runs in."""
        path = os.path.join(self.engine.directory, 'marker.xpi')
        manifest = {'manifest_version': 3, 'name': 'Marker', 'version': '1.0',
            'browser_specific_settings': {'gecko': {'id': 'marker@iroise.test'}},
            'content_scripts': [{'matches': ['http://127.0.0.1/*'], 'js': ['mark.js']}],
            'permissions': ['tabs', 'menus'], 'action': {'default_popup': 'popup.html'},
            'background': {'scripts': ['background.js']},
            'options_ui': {'page': 'options.html', 'open_in_tab': True}}
        with zipfile.ZipFile(path, 'w') as package:
            package.writestr('manifest.json', json.dumps(manifest))
            package.writestr('mark.js', "document.documentElement.dataset.marked = 'yes';"
                "browser.runtime.onMessage.addListener(said => { document.documentElement.dataset.said = said; });")
            package.writestr('background.js', "browser.menus.create({id: 'say', title: 'Say hello', contexts: ['page']});"
                "browser.menus.onClicked.addListener((info, tab) => browser.tabs.sendMessage(tab.id, 'hello'));")
            package.writestr('popup.html', '<!doctype html><script src="popup.js"></script><p>Popup</p>')
            package.writestr('popup.js', 'browser.tabs.query({active: true, currentWindow: true})'
                '.then(tabs => { document.title = "active " + tabs[0].url; });')
            package.writestr('options.html', '<!doctype html><title>Marker options</title><p>Options</p>')
        return path

    def listed(self, predicate, timeout=30):
        message = self.engine.wait_for('EXTENSIONS', lambda message: predicate(json.loads(message.text)), timeout)
        return json.loads(message.text)

    def install(self):
        self.engine.send('EXTENSION_INSTALL', text=self.package(), view=0)
        prompt = self.engine.wait_for('EXTENSION_PROMPT', timeout=30)
        self.engine.send('EXTENSION_ANSWER', a=prompt.a, b=prompt.b, c=1, view=0)
        return self.listed(lambda extensions: len(extensions) == 1 and extensions[0]['loaded'])[0]

    loads = 0

    def marked(self):
        # NB: An address of its own each time: the engine only reports an address that changed, which load() waits for.
        self.loads += 1
        self.engine.load(self.server.url(f'one.html?{self.loads}'))
        return self.engine.eval("document.documentElement.dataset.marked || ''") == 'yes'

    def packages_kept(self):
        return [name for _, _, names in os.walk(self.engine.home) for name in names if name.endswith('.xpi')]

    def test_an_extension_is_installed_disabled_and_removed(self):
        self.engine.send('EXTENSION_INSTALL', text=self.package(), view=0)
        prompt = self.engine.wait_for('EXTENSION_PROMPT', timeout=30)
        self.assertEqual(prompt.b, constant('EXTENSION_PROMPT_INSTALL'))
        self.engine.send('EXTENSION_ANSWER', a=prompt.a, b=prompt.b, c=1, view=0)
        installed = self.listed(lambda extensions: len(extensions) == 1)[0]
        self.assertEqual((installed['name'], installed['enabled']), ('Marker', True))
        self.assertTrue(self.marked(), 'the content script did not run')

        self.engine.send('EXTENSION_SET_ENABLED', a=0, text=installed['id'], view=0)
        self.listed(lambda extensions: len(extensions) == 1 and not extensions[0]['enabled'])
        self.assertFalse(self.marked(), 'a disabled extension still ran')

        self.engine.send('EXTENSION_REMOVE', text=installed['id'], view=0)
        self.listed(lambda extensions: not extensions)
        # NB: Upstream only marks it removed in a browser that does not own its profile (main.cpp).
        self.assertEqual(self.packages_kept(), [])

    def test_the_toolbar_button_opens_a_popup_that_sees_the_tab(self):
        installed = self.install()
        self.assertTrue(installed['hasAction'])
        url = self.server.url('one.html')
        self.engine.load(url)
        self.engine.send('EXTENSION_CLICK', text=installed['id'], view=0)
        popup = self.engine.wait_for('EXTENSION_POPUP', lambda message: message.a == 1, timeout=30)
        self.engine.wait_for('TITLE', lambda message: message.view == popup.view and message.text == 'active ' + url, timeout=30)
        self.engine.send('DESTROY_VIEW', view=popup.view)
        self.engine.wait_for('EXTENSION_POPUP', lambda message: message.a == 0 and message.view == popup.view)

    def test_a_long_press_offers_the_extension_menu_items(self):
        self.install()
        self.engine.load(self.server.url('one.html'))
        x, y = self.engine.WIDTH // 2, self.engine.HEIGHT - 100
        # The background page may still be starting.
        for attempt in range(10):
            self.engine.send('CONTEXT_MENU', c=x, d=y)
            try:
                menu = json.loads(self.engine.wait_for('CONTEXT_MENU_ITEMS', timeout=3).text)
                break
            except TimeoutError:
                if attempt == 9:
                    raise
        self.assertEqual([item['title'] for item in menu], ['Say hello'])
        self.engine.send('CONTEXT_MENU_CLICK', text=menu[0]['id'])
        for _ in range(50):
            if self.engine.eval("document.documentElement.dataset.said || ''") == 'hello':
                break
            self.engine.pump(0.1)
        self.assertEqual(self.engine.eval("document.documentElement.dataset.said"), 'hello')

    def test_the_options_page_opens_in_a_tab(self):
        installed = self.install()
        self.assertTrue(installed['hasOptions'])
        self.engine.load(self.server.url('one.html'))
        self.engine.send('EXTENSION_OPTIONS', text=installed['id'], view=0)
        tab = self.engine.wait_for('NEW_VIEW', timeout=30)
        self.engine.wait_for('TITLE', lambda message: message.view == tab.view and message.text == 'Marker options', timeout=30)

    def test_a_declined_extension_is_not_installed(self):
        self.engine.send('EXTENSION_INSTALL', text=self.package(), view=0)
        prompt = self.engine.wait_for('EXTENSION_PROMPT', timeout=30)
        self.engine.send('EXTENSION_ANSWER', a=prompt.a, b=prompt.b, c=0, view=0)
        self.listed(lambda extensions: not extensions)


class Crashes(EngineTest):
    def test_a_crashed_page_is_reported_and_loads_again(self):
        self.engine.load(page('one.html'))
        pages = self.engine.page_processes()
        self.assertTrue(pages, 'no WebContent process found')
        for pid in pages:
            os.kill(pid, signal.SIGKILL)
        self.engine.wait_for('CRASHED')
        self.engine.load(page('two.html'))
        self.assertEqual(self.engine.eval('document.title'), 'Two')


if __name__ == '__main__':
    unittest.main()
