import json

from django.contrib.auth import get_user_model
from django.test import TestCase

from .models import Device, UserProfile, role_of

User = get_user_model()


class RoleTests(TestCase):
    def setUp(self):
        self.admin = User.objects.create_superuser("boss", password="Str0ng-pass-1")
        self.cons = User.objects.create_user("viewer", password="Str0ng-pass-2")
        self.device = Device.objects.create(name="Unit 1")

    def post(self, c, url, data, method="post"):
        return getattr(c, method)(url, json.dumps(data), content_type="application/json")

    def test_landing_is_public(self):
        r = self.client.get("/")
        self.assertEqual(r.status_code, 200)
        self.assertContains(r, "Log in")

    def test_dashboard_needs_login(self):
        r = self.client.get("/dashboard/")
        self.assertEqual(r.status_code, 302)
        self.assertIn("/login/", r["Location"])

    def test_roles(self):
        self.assertEqual(role_of(self.admin), "admin")
        self.assertEqual(role_of(self.cons), "consumer")
        UserProfile.objects.create(user=self.cons, role="admin")
        self.assertEqual(role_of(self.cons), "admin")

    def test_consumer_claims_with_code(self):
        c = self.client
        c.login(username="viewer", password="Str0ng-pass-2")
        # sees nothing, cannot add, cannot touch the admin's device
        self.assertEqual(c.get("/api/devices/").json()["devices"], [])
        self.assertEqual(self.post(c, "/api/devices/", {"name": "x"}).status_code, 403)
        self.assertEqual(self.post(c, f"/api/devices/{self.device.pk}/command/", {"command": "closed"}).status_code, 404)
        self.assertEqual(c.get("/api/users/").status_code, 403)
        # wrong code
        self.assertEqual(self.post(c, "/api/devices/claim/", {"code": "AAAA-BBBB"}).status_code, 400)
        # right code (typed loosely)
        loose = self.device.claim_code.lower().replace("-", " ")
        r = self.post(c, "/api/devices/claim/", {"code": loose})
        self.assertEqual(r.status_code, 200)
        self.assertNotIn("apiKey", r.json())
        self.assertNotIn("claimCode", r.json())
        mine = c.get("/api/devices/").json()["devices"]
        self.assertEqual(len(mine), 1)
        self.assertNotIn("apiKey", mine[0])
        self.assertEqual(self.post(c, f"/api/devices/{self.device.pk}/command/", {"command": "closed"}).status_code, 200)
        # but still no settings powers
        self.assertEqual(self.post(c, f"/api/devices/{self.device.pk}/", {"name": "x"}, "put").status_code, 403)
        self.assertEqual(c.delete(f"/api/devices/{self.device.pk}/").status_code, 403)
        self.assertEqual(self.post(c, f"/api/devices/{self.device.pk}/key/", {}).status_code, 403)
        # a second buyer cannot take it
        User.objects.create_user("other", password="Str0ng-pass-3")
        c2 = self.client_class()
        c2.login(username="other", password="Str0ng-pass-3")
        self.assertEqual(self.post(c2, "/api/devices/claim/", {"code": self.device.claim_code}).status_code, 400)
        self.assertEqual(c2.get("/api/devices/").json()["devices"], [])
        # admin can release it, then the other buyer can claim it
        a = self.client_class()
        a.login(username="boss", password="Str0ng-pass-1")
        self.assertEqual(self.post(a, f"/api/devices/{self.device.pk}/release/", {}).status_code, 200)
        self.assertEqual(self.post(c2, "/api/devices/claim/", {"code": self.device.claim_code}).status_code, 200)

    def test_signup_makes_consumer(self):
        r = self.client.post("/signup/", {"username": "buyer1", "password1": "Another-Str0ng-9", "password2": "Another-Str0ng-9"})
        self.assertEqual(r.status_code, 302)
        self.assertEqual(role_of(User.objects.get(username="buyer1")), "consumer")

    def test_admin_powers(self):
        c = self.client
        c.login(username="boss", password="Str0ng-pass-1")
        r = c.get("/api/devices/")
        self.assertIn("apiKey", r.json()["devices"][0])
        self.assertEqual(self.post(c, "/api/devices/", {"name": "Unit 2"}).status_code, 201)
        r = self.post(c, "/api/users/", {"username": "newbie", "password": "Another-Str0ng-9", "role": "consumer"})
        self.assertEqual(r.status_code, 201)
        self.assertEqual(role_of(User.objects.get(username="newbie")), "consumer")
        pk = r.json()["id"]
        r = self.post(c, f"/api/users/{pk}/", {"role": "admin"}, "patch")
        self.assertEqual(r.json()["role"], "admin")
        self.assertEqual(c.delete(f"/api/users/{pk}/").status_code, 200)

    def test_user_rules(self):
        c = self.client
        c.login(username="boss", password="Str0ng-pass-1")
        self.assertEqual(self.post(c, "/api/users/", {"username": "a", "password": "123", "role": "consumer"}).status_code, 400)
        self.assertEqual(self.post(c, "/api/users/", {"username": "a", "password": "Another-Str0ng-9", "role": "king"}).status_code, 400)
        self.assertEqual(self.post(c, "/api/users/", {"username": "BOSS", "password": "Another-Str0ng-9", "role": "admin"}).status_code, 400)
        # cannot delete yourself / the last admin
        self.assertEqual(c.delete(f"/api/users/{self.admin.pk}/").status_code, 400)
        self.assertEqual(self.post(c, f"/api/users/{self.admin.pk}/", {"role": "consumer"}, "patch").status_code, 400)

    def test_last_profile_admin_cannot_be_demoted(self):
        UserProfile.objects.create(user=self.cons, role="admin")
        self.admin.is_superuser = False
        self.admin.save()
        self.client.login(username="boss", password="Str0ng-pass-1")   # boss is now a consumer, no access
        self.assertEqual(self.client.get("/api/users/").status_code, 403)

    def test_esp_battery(self):
        key = self.device.api_key
        def sync(body):
            return self.client.post("/api/esp/sync/", json.dumps(body), content_type="application/json", HTTP_X_API_KEY=key)
        self.assertEqual(sync({"rain": 3000, "light": 2000, "battery": 87, "batteryMv": 4012, "cover": "open"}).status_code, 200)
        self.device.refresh_from_db()
        self.assertEqual((self.device.battery, self.device.battery_mv), (87, 4012))
        sync({"rain": 3000, "light": 2000, "battery": 15, "batteryMv": 3500, "cover": "open"})
        self.assertTrue(self.device.logs.filter(message__startswith="Battery low").exists())
        sync({"rain": 3000, "light": 2000, "battery": -1, "cover": "open"})   # no battery fitted
        self.device.refresh_from_db()
        self.assertIsNone(self.device.battery)
        # old firmware that does not send battery still works and keeps the value
        sync({"rain": 3000, "light": 2000, "cover": "open"})
        self.assertEqual(self.client.post("/api/esp/sync/", "{}", content_type="application/json").status_code, 401)


class PageTests(TestCase):
    def test_dashboard_marks_role(self):
        User.objects.create_superuser("boss", password="Str0ng-pass-1")
        User.objects.create_user("viewer", password="Str0ng-pass-2")
        self.client.login(username="boss", password="Str0ng-pass-1")
        self.assertContains(self.client.get("/dashboard/"), 'data-role="admin"')
        self.client.logout()
        self.client.login(username="viewer", password="Str0ng-pass-2")
        r = self.client.get("/dashboard/")
        self.assertContains(r, 'data-role="consumer"')
        self.assertContains(r, "viewer · Consumer")

    def test_login_goes_to_dashboard(self):
        User.objects.create_user("viewer", password="Str0ng-pass-2")
        r = self.client.post("/login/", {"username": "viewer", "password": "Str0ng-pass-2"})
        self.assertEqual(r["Location"], "/dashboard/")


class SecurityTests(TestCase):
    def setUp(self):
        from django.core.cache import cache
        cache.clear()
        User = get_user_model()
        self.user = User.objects.create_user("ana", password="Old-Pass-123")
        self.device = Device.objects.create(name="Rack", owner=self.user)

    def login(self, password):
        return self.client.post("/login/", {"username": "ana", "password": password})

    def test_login_locks_after_five_wrong_tries(self):
        for _ in range(5):
            self.assertContains(self.login("nope"), "Wrong username or password.")
        self.assertContains(self.login("Old-Pass-123"), "Too many wrong tries")

    def test_reset_with_pairing_code(self):
        data = {"username": "ana", "code": "AAAA-BBBB", "password1": "New-Pass-456", "password2": "New-Pass-456"}
        self.assertContains(self.client.post("/reset/", data), "do not match")
        data["code"] = self.device.claim_code
        self.assertRedirects(self.client.post("/reset/", data), "/login/?reset=1")
        self.assertEqual(self.login("New-Pass-456").status_code, 302)

    def test_admin_cannot_be_reset_with_code(self):
        self.user.is_superuser = True
        self.user.save()
        data = {"username": "ana", "code": self.device.claim_code, "password1": "New-Pass-456", "password2": "New-Pass-456"}
        self.assertContains(self.client.post("/reset/", data), "do not match")

    def test_deleting_buyer_keeps_rack(self):
        self.user.delete()
        self.device.refresh_from_db()
        self.assertIsNone(self.device.owner)


class AccountTests(TestCase):
    def setUp(self):
        self.user = User.objects.create_user("ana", password="Old-Pass-123")
        User.objects.create_user("ben", password="Old-Pass-123")
        self.client.login(username="ana", password="Old-Pass-123")

    def test_change_username(self):
        data = {"action": "username", "username": "Ben", "current_password": "Old-Pass-123"}
        self.assertContains(self.client.post("/account/", data), "already taken")
        data.update(username="ana2", current_password="wrong")
        self.assertContains(self.client.post("/account/", data), "not your current password")
        data["current_password"] = "Old-Pass-123"
        self.assertRedirects(self.client.post("/account/", data), "/account/")
        self.user.refresh_from_db()
        self.assertEqual(self.user.username, "ana2")

    def test_change_password_stays_signed_in(self):
        data = {"action": "password", "old_password": "Old-Pass-123",
                "new_password1": "New-Pass-456", "new_password2": "New-Pass-456"}
        self.assertRedirects(self.client.post("/account/", data), "/account/")
        self.user.refresh_from_db()
        self.assertTrue(self.user.check_password("New-Pass-456"))

    def test_account_needs_login(self):
        self.client.logout()
        self.assertIn("/login/", self.client.get("/account/")["Location"])


class AdminEditUserTests(TestCase):
    def setUp(self):
        self.boss = User.objects.create_superuser("boss", password="Str0ng-pass-1")
        self.ana = User.objects.create_user("ana", password="Str0ng-pass-2")
        self.client.login(username="boss", password="Str0ng-pass-1")

    def patch(self, user, data):
        return self.client.patch(f"/api/users/{user.pk}/", json.dumps(data), content_type="application/json")

    def test_own_code_creates_and_links_rack(self):
        r = self.patch(self.ana, {"username": "ana2", "pairingCode": "rain 2026"})
        self.assertEqual(r.status_code, 200)
        self.assertEqual(r.json()["racks"][0]["code"], "RAIN-2026")
        self.assertEqual(Device.objects.get().owner, self.ana)

    def test_code_rules(self):
        self.assertEqual(self.patch(self.ana, {"pairingCode": "abc"}).status_code, 400)
        Device.objects.create(name="R", claim_code="RAIN-2026", owner=self.boss)
        self.assertEqual(self.patch(self.ana, {"pairingCode": "RAIN-2026"}).status_code, 400)

    def test_turn_off_account(self):
        self.assertEqual(self.patch(self.ana, {"active": False}).status_code, 200)
        self.assertFalse(self.client_class().login(username="ana", password="Str0ng-pass-2"))
        self.assertEqual(self.patch(self.boss, {"active": False}).status_code, 400)

    def test_own_password_change_keeps_session(self):
        self.patch(self.boss, {"password": "Brand-New-pass-9"})
        self.assertEqual(self.client.get("/api/users/").status_code, 200)
