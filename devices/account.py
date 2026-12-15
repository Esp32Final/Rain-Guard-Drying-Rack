"""Account settings: change your own username or password."""
from django import forms
from django.contrib import messages
from django.contrib.auth import get_user_model, update_session_auth_hash
from django.contrib.auth.decorators import login_required
from django.contrib.auth.forms import PasswordChangeForm
from django.contrib.auth.validators import UnicodeUsernameValidator
from django.shortcuts import redirect, render

from .models import role_of


class UsernameForm(forms.Form):
    username = forms.CharField(max_length=150, validators=[UnicodeUsernameValidator()])
    current_password = forms.CharField(widget=forms.PasswordInput, strip=False)

    def __init__(self, user, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.user = user

    def clean_username(self):
        name = self.cleaned_data["username"]
        if get_user_model().objects.filter(username__iexact=name).exclude(pk=self.user.pk).exists():
            raise forms.ValidationError("That username is already taken.")
        return name

    def clean_current_password(self):
        value = self.cleaned_data["current_password"]
        if not self.user.check_password(value):
            raise forms.ValidationError("That is not your current password.")
        return value


@login_required
def account(request):
    action = request.POST.get("action")
    # A separate copy, so a rejected username never shows up as the signed-in name.
    user = get_user_model().objects.get(pk=request.user.pk)
    name_form = UsernameForm(user, request.POST if action == "username" else None,
                             initial={"username": user.get_username()})
    pass_form = PasswordChangeForm(user, request.POST if action == "password" else None)
    pass_form.fields["old_password"].widget.attrs.pop("autofocus", None)  # no keyboard pop-up on open

    if action == "username" and name_form.is_valid():
        user.username = name_form.cleaned_data["username"]
        user.save(update_fields=["username"])
        messages.success(request, "Username changed.")
        return redirect("account")
    if action == "password" and pass_form.is_valid():
        update_session_auth_hash(request, pass_form.save())
        messages.success(request, "Password changed.")
        return redirect("account")
    return render(request, "account.html", {"name_form": name_form, "pass_form": pass_form, "role": role_of(user)})
